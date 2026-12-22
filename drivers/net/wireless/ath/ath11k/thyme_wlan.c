// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi thyme: QTI power requests for the built-in ath11k PCI driver. */
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/uaccess.h>
#include <net/cfg80211.h>

static ssize_t thyme_wlan_write(struct file *file, const char __user *src,
                                size_t size, loff_t *pos)
{
 char buf[8] = {};
 struct net_device *ndev;
 bool on;
 int err = 0;
 if (!size || size >= sizeof(buf))
  return -EINVAL;
 if (copy_from_user(buf, src, size))
  return -EFAULT;
 if (memchr(buf, 0, size - 1))
  return -EINVAL;
 on = sysfs_streq(buf, "ON");
 if (!on && !sysfs_streq(buf, "OFF"))
  return -EINVAL;

 rtnl_lock();
 ndev = __dev_get_by_name(&init_net, "wlan0");
 if (!ndev || !ndev->ieee80211_ptr || !netif_device_present(ndev)) {
  err = -ENODEV;
 } else if (!on && netif_running(ndev)) {
  dev_close(ndev);
 }
 /* mac80211 stays registered. Android brings the interface up through nl80211. */
 rtnl_unlock();
 pr_info_ratelimited("thyme-wlan: %s status=%d\n", on ? "ON" : "OFF", err);
 if (err)
  return err;
 return size;
}
static const struct file_operations thyme_wlan_fops = {
 .owner = THIS_MODULE,
 .write = thyme_wlan_write,
};
static struct miscdevice thyme_wlan_dev = {
 .minor = MISC_DYNAMIC_MINOR,
 .name = "wlan",
 .fops = &thyme_wlan_fops,
 .mode = 0600,
};
static int __init thyme_wlan_init(void)
{
 return misc_register(&thyme_wlan_dev);
}
late_initcall(thyme_wlan_init);

