// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/gpio/consumer.h>
#include <linux/regmap.h>
#include <linux/delay.h>
#include <linux/sched.h>
#include <linux/math.h>
#include "thyme-wave.h"

/* AW8697 register definitions matching Xiaomi Mi 10S stock aw8697_reg.h */
#define AW8697_REG_ID			0x00
#define AW8697_REG_SYSST		0x01
#define AW8697_REG_SYSINT		0x02
#define AW8697_REG_SYSCTRL		0x04
#define AW8697_REG_GO			0x05
#define AW8697_REG_WAVSEQ1		0x07
#define AW8697_REG_WAVSEQ2		0x08
#define AW8697_REG_WAVLOOP1		0x0f
#define AW8697_REG_PWMPRC		0x2d
#define AW8697_REG_PWMDBG		0x2e
#define AW8697_REG_BSTCFG		0x34
#define AW8697_REG_ANADBG		0x35
#define AW8697_REG_DATDBG		0x39
#define AW8697_REG_BSTDBG4		0x3a
#define AW8697_REG_PRLVL		0x3e
#define AW8697_REG_GLB_STATE		0x46
#define AW8697_REG_BST_AUTO		0x47
#define AW8697_REG_DETCTRL		0x5f

#define AW8697_SYSCTRL_BST_MODE_BOOST	(1u << 1)
#define AW8697_SYSCTRL_STANDBY		(1u << 0)
/* Real fault bits in SYSST (0x01): BSTERRS|OVS|OCDS|OTS (exclude UVLS 0x20, normal in standby) */
#define AW8697_SYSST_FAULT_MASK		0xc6u
/* BSTDBG4[5:1] = (Vout - 6.0V) / 0.142V: 0x12 => ~8.55V (crisp, avoids BSTERRI) */
#define AW8697_BST_VOL_8V5		(0x12u << 1)

struct motor {
	struct device *dev;
	struct regmap *map;
	struct gpio_desc *reset;
	struct work_struct work, gain_work;
	bool active;
	int active_id;
	struct delayed_work stop;
	struct mutex lock;
	unsigned int gain, level, duration_ms;
};

/*
 * Map InputFF level (0..65535) and QTI VibratorOL FF_GAIN (0..32767) onto
 * AW8697 DATDBG reg 0x39: [0x1e..0x80] matching Xiaomi stock aw8697.c.
 */
static unsigned int aw8697_hw_gain(unsigned int level, unsigned int gain)
{
	unsigned int g = min(gain * 2u, 65535u);
	unsigned int v = (level * g) / 65535u;

	if (!v)
		return 0;
	return clamp(DIV_ROUND_CLOSEST(v * 0x80u, 65535u), 0x1eu, 0x80u);
}

static void quiet(struct motor *m)
{
	regmap_write(m->map, AW8697_REG_GO, 0);
	regmap_update_bits(m->map, AW8697_REG_SYSCTRL,
			   AW8697_SYSCTRL_STANDBY, AW8697_SYSCTRL_STANDBY);
}

static int aw8697_hw_init(struct motor *m, bool hard_reset)
{
	static const struct reg_sequence init[] = {
		{AW8697_REG_GO, 0}, {0x21, 8}, {0x22, 0}, {0x40, 8}, {0x41, 0}
	};
	unsigned int v = 0;
	int i, r;

	if (hard_reset) {
		gpiod_set_value_cansleep(m->reset, 1);
		msleep(5);
		gpiod_set_value_cansleep(m->reset, 0);
		msleep(10);
	}
	r = regmap_read(m->map, AW8697_REG_ID, &v);
	if (r || v != 0x97)
		return r ? r : -ENODEV;
	r = regmap_update_bits(m->map, AW8697_REG_SYSCTRL, 0x2f, 0x21);
	if (!r)
		r = regmap_multi_reg_write(m->map, init, ARRAY_SIZE(init));
	for (i = 0; !r && i < ARRAY_SIZE(wave); i++)
		r = regmap_write(m->map, 0x42, wave[i]);
	if (!r)
		r = regmap_write(m->map, 0x40, 8);
	if (!r)
		r = regmap_write(m->map, 0x41, 0);
	for (i = 0; !r && i < ARRAY_SIZE(wave); i++) {
		r = regmap_read(m->map, 0x42, &v);
		if (!r && v != wave[i])
			r = -EIO;
	}
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_SYSCTRL, 0x20, 0);
	/* Match Xiaomi stock aw8697_haptic_init: disable protect shutdown (0x5f/0x2d/0x3e). */
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_DETCTRL, 0x20, 0x20);
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_PWMPRC, 0x80, 0x00);
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_PRLVL, 0x80, 0x00);
	/* 24kHz PWM, 4.65A IOC, 3.5A peak, ~8.55V boost, manual boost control. */
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_PWMDBG, 0x60, 0x40);
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_ANADBG, 0x0c, 0x0c);
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_BSTCFG, 0x07, 0x05);
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_BSTDBG4, 0x3e, AW8697_BST_VOL_8V5);
	if (!r)
		r = regmap_update_bits(m->map, AW8697_REG_BST_AUTO, 0x04, 0x00);
	/* Full-scale wave 3 looped continuously until quiet() stops playback. */
	if (!r)
		r = regmap_write(m->map, AW8697_REG_WAVSEQ1, 3);
	if (!r)
		r = regmap_write(m->map, AW8697_REG_WAVSEQ2, 0);
	if (!r)
		r = regmap_write(m->map, AW8697_REG_WAVLOOP1, 0xf0);
	/* Clear latched SYSINT flags. */
	if (!r)
		regmap_read(m->map, AW8697_REG_SYSINT, &v);
	return r;
}

static void finish_pulse(struct work_struct *w)
{
	struct motor *m = container_of(to_delayed_work(w), struct motor, stop);
	unsigned int state = 0, irq = 0;

	mutex_lock(&m->lock);
	regmap_read(m->map, AW8697_REG_GLB_STATE, &state);
	regmap_read(m->map, AW8697_REG_SYSINT, &irq);
	pr_info_ratelimited("aw8697 finish state=%u irq=%x\n", state, irq);
	m->active = false;
	quiet(m);
	WRITE_ONCE(m->gain, 32767);
	mutex_unlock(&m->lock);
}

static void apply_gain(struct work_struct *w)
{
	struct motor *m = container_of(w, struct motor, gain_work);
	unsigned int level, gain, hw;
	int rc = 0;

	mutex_lock(&m->lock);
	level = READ_ONCE(m->level);
	gain = READ_ONCE(m->gain);
	hw = aw8697_hw_gain(level, gain);
	if (m->active)
		rc = regmap_write(m->map, AW8697_REG_DATDBG, hw);
	pr_info_ratelimited("THYME138 amplitude active=%d level=%u gain=%u hw=%u rc=%d\n",
			    m->active, level, gain, hw, rc);
	mutex_unlock(&m->lock);
}

static void pulse(struct work_struct *w)
{
	struct motor *m = container_of(w, struct motor, work);
	unsigned int level, gain, hw, dur;
	unsigned int sysctrl = 0, bst = 0, st = 0, irq = 0, seq1 = 0;
	bool was_active;
	int ret;

	cancel_delayed_work_sync(&m->stop);
	mutex_lock(&m->lock);
	was_active = m->active;
	level = READ_ONCE(m->level);
	gain = READ_ONCE(m->gain);
	hw = aw8697_hw_gain(level, gain);
	if (!hw) {
		m->active = false;
		quiet(m);
		goto out;
	}
	/* Self-heal if brownout/POR or boost/OCP fault latched or cleared config. */
	regmap_read(m->map, AW8697_REG_SYSST, &st);
	regmap_read(m->map, AW8697_REG_BSTDBG4, &bst);
	regmap_read(m->map, AW8697_REG_WAVSEQ1, &seq1);
	if ((st & AW8697_SYSST_FAULT_MASK) || (bst & 0x3e) != AW8697_BST_VOL_8V5 || seq1 != 3) {
		dev_warn_ratelimited(m->dev,
				     "aw8697 recovering fault st=%x bst=%x seq1=%x\n",
				     st, bst, seq1);
		m->active = false;
		was_active = false;
		ret = aw8697_hw_init(m, true);
		if (ret) {
			dev_err_ratelimited(m->dev, "aw8697 recovery failed rc=%d\n", ret);
			goto out;
		}
	}
	if (was_active) {
		quiet(m);
		usleep_range(500, 800);
	}
	regmap_read(m->map, AW8697_REG_SYSINT, &irq);
	ret = regmap_write(m->map, AW8697_REG_DATDBG, hw);
	if (!ret)
		ret = regmap_update_bits(m->map, AW8697_REG_SYSCTRL,
					 0x2f, AW8697_SYSCTRL_BST_MODE_BOOST);
	usleep_range(1000, 1200);
	level = READ_ONCE(m->level);
	gain = READ_ONCE(m->gain);
	hw = aw8697_hw_gain(level, gain);
	if (!hw) {
		m->active = false;
		quiet(m);
		goto out;
	}
	if (!ret)
		ret = regmap_write(m->map, AW8697_REG_DATDBG, hw);
	if (!ret)
		ret = regmap_write(m->map, AW8697_REG_GO, 1);
	regmap_read(m->map, AW8697_REG_SYSCTRL, &sysctrl);
	regmap_read(m->map, AW8697_REG_BSTDBG4, &bst);
	regmap_read(m->map, AW8697_REG_SYSST, &st);
	pr_info_ratelimited("aw8697 pulse139 rc=%d hw=%u sysctrl=%x bst=%x st=%x irq=%x dur=%u\n",
			    ret, hw, sysctrl, bst, st, irq, READ_ONCE(m->duration_ms));
	m->active = !ret;
	if (ret) {
		quiet(m);
	} else {
		dur = READ_ONCE(m->duration_ms);
		dur = dur ? min(dur, 10000u) : 5000u;
		schedule_delayed_work(&m->stop, msecs_to_jiffies(dur));
	}
out:
	mutex_unlock(&m->lock);
}

static int upload(struct input_dev *d, struct ff_effect *e, struct ff_effect *old)
{
	struct motor *m = input_get_drvdata(d);

	if (e->type != FF_CONSTANT && e->type != FF_RUMBLE)
		return -EINVAL;
	if (e->id == READ_ONCE(m->active_id) && READ_ONCE(m->active)) {
		unsigned int level = e->type == FF_CONSTANT ?
			min(65535, abs((int)e->u.constant.level) * 2) :
			max(e->u.rumble.strong_magnitude, e->u.rumble.weak_magnitude);
		WRITE_ONCE(m->level, level);
		schedule_work(&m->gain_work);
	}
	return 0;
}

static void gain(struct input_dev *d, u16 v)
{
	struct motor *m = input_get_drvdata(d);

	WRITE_ONCE(m->gain, v);
	schedule_work(&m->gain_work);
}

static int play(struct input_dev *d, int id, int value)
{
	struct motor *m = input_get_drvdata(d);
	struct ff_effect *e;
	unsigned int v = 0;

	if (id < 0 || id >= d->ff->max_effects)
		return -EINVAL;
	e = &d->ff->effects[id];
	if (value > 0)
		v = e->type == FF_CONSTANT ?
			min(65535, abs((int)e->u.constant.level) * 2) :
			max(e->u.rumble.strong_magnitude, e->u.rumble.weak_magnitude);
	WRITE_ONCE(m->active_id, id);
	WRITE_ONCE(m->duration_ms, e->replay.length);
	WRITE_ONCE(m->level, v);
	if (value <= 0)
		WRITE_ONCE(m->gain, 32767);
	schedule_work(&m->work);
	return 0;
}

static void cleanup(void *data)
{
	struct motor *m = data;

	cancel_work_sync(&m->work);
	cancel_work_sync(&m->gain_work);
	cancel_delayed_work_sync(&m->stop);
	quiet(m);
	gpiod_set_value_cansleep(m->reset, 1);
}

static int probe(struct i2c_client *c)
{
	struct device *dev = &c->dev;
	static const struct regmap_config cfg = {
		.reg_bits = 8, .val_bits = 8, .max_register = 0x7f
	};
	struct motor *m;
	struct input_dev *d;
	int r;

	if (c->addr != 0x5a)
		return -ENODEV;
	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->dev = dev;
	m->map = devm_regmap_init_i2c(c, &cfg);
	if (IS_ERR(m->map))
		return PTR_ERR(m->map);
	m->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(m->reset))
		return dev_err_probe(dev, PTR_ERR(m->reset), "reset\n");
	mutex_init(&m->lock);
	INIT_WORK(&m->work, pulse);
	INIT_WORK(&m->gain_work, apply_gain);
	m->active_id = -1;
	INIT_DELAYED_WORK(&m->stop, finish_pulse);
	m->gain = 32767;
	r = devm_add_action_or_reset(dev, cleanup, m);
	if (r)
		return r;
	r = aw8697_hw_init(m, true);
	if (r)
		return dev_err_probe(dev, r, "aw8697 wave verify\n");
	d = devm_input_allocate_device(dev);
	if (!d)
		return -ENOMEM;
	d->name = "aw8697_haptic";
	d->id.bustype = BUS_I2C;
	input_set_drvdata(d, m);
	input_set_capability(d, EV_FF, FF_RUMBLE);
	input_set_capability(d, EV_FF, FF_CONSTANT);
	input_set_capability(d, EV_FF, FF_GAIN);
	r = input_ff_create(d, 16);
	if (r)
		return r;
	d->ff->upload = upload;
	d->ff->playback = play;
	d->ff->set_gain = gain;
	r = input_register_device(d);
	dev_info(dev, "aw8697 wave verified boost=8.5V protect_off wave=3 input=%d\n", r);
	return r;
}

static const struct of_device_id ids[] = {
	{ .compatible = "awinic,aw8697" },
	{}
};
static struct i2c_driver drv = {
	.driver = { .name = "thyme-aw8697", .of_match_table = ids },
	.probe = probe,
};
module_i2c_driver(drv);
MODULE_LICENSE("GPL");
