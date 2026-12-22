#include <linux/mhi.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/mod_devicetable.h>
#include <linux/gpio/consumer.h>
#include <linux/of.h>
#define SIZE156 32768
struct efs156 {
 enum { HELLO156, OFFER156, TABLE156, DATA156, END156 } step;
 struct {u32 base, length;} part[8];
 u32 expected, pos, index, nr, total;
 struct gpio_desc *err, *status;
 struct delayed_work monitor;
 struct mhi_device *m;
 int last;
};
static void monitor156(struct work_struct *w)
{
 struct efs156 *s=container_of(to_delayed_work(w),struct efs156,monitor);
 int err=gpiod_get_value_cansleep(s->err), ready=gpiod_get_value_cansleep(s->status);
 if (s->last!=err*2+ready) {
  dev_info(&s->m->dev,"THYME156 pins err=%d status=%d\n",err,ready);
  s->last=err*2+ready;
 }
 schedule_delayed_work(&s->monitor,msecs_to_jiffies(50));
}
static void thyme_efs_rx(struct mhi_device *m, struct mhi_result *r)
{
 struct efs156 *s=dev_get_drvdata(&m->dev);
 __le32 *h=r->buf_addr, *tx;
 u32 cmd=0, bytes=r->bytes_xferd, n=0, addr=0, len=0, i;
 int rc;
 if (r->transaction_status || !s || !h || bytes>SIZE156) return;
 if (s->step!=TABLE156 && s->step!=DATA156) {
  if (bytes<8 || le32_to_cpu(h[1])!=bytes) goto invalid;
  cmd=le32_to_cpu(h[0]);
  dev_info(&m->dev,"THYME156 EFS cmd=%u bytes=%u step=%u\n",cmd,bytes,s->step);
 }
 switch(s->step) {
 case HELLO156:
  if(cmd!=1 || bytes!=48 || le32_to_cpu(h[5])!=2) goto invalid;
  n=48; s->step=OFFER156; break;
 case OFFER156:
  if(cmd!=9 || bytes!=16) goto invalid;
  addr=le32_to_cpu(h[2]);len=le32_to_cpu(h[3]);
  dev_info(&m->dev,"THYME156 EFS table bytes=%u\n",len);
  if(!addr || !len || len%52 || len>8*52 || addr>U32_MAX-len) goto invalid;
  n=16; s->step=TABLE156; break;
 case TABLE156:
  if (bytes!=s->expected) goto invalid;
  s->nr=bytes/52;s->index=0;s->pos=0;s->total=0;
  for (i=0;i<s->nr;i++) {
   __le32 *e=h+13*i;
   u32 base=le32_to_cpu(e[1]), size=le32_to_cpu(e[2]);
   dev_info(&m->dev,"THYME156 EFS region=%u bytes=%u\n",i,size);
   if (!base || !size || size>8*1024*1024 || base>U32_MAX-size) goto invalid;
   s->part[i].base=base;s->part[i].length=size;s->total+=size;
   if(s->total>24*1024*1024) goto invalid;
  }
  s->step=DATA156;
  goto next_chunk;
 case DATA156:
  if(bytes!=s->expected) goto invalid;
  s->pos+=bytes;
  if(s->pos==s->part[s->index].length) {
   dev_info(&m->dev,"THYME156 EFS discarded region=%u bytes=%u\n",s->index,s->pos);
   s->pos=0;
   if(++s->index==s->nr){n=8;s->step=END156;break;}
  }
next_chunk:
  addr=s->part[s->index].base+s->pos;
  len=min_t(u32,SIZE156,s->part[s->index].length-s->pos);n=16;break;
 case END156:
  if(cmd!=8 || bytes!=8) goto invalid;
  dev_info(&m->dev,"THYME156 EFS session complete bytes=%u\n",s->total);
  s->step=HELLO156;break;
 }
 memzero_explicit(h,bytes);
 s->expected=len;
 tx=n?kzalloc(n,GFP_ATOMIC):NULL;
 if(n && !tx) return;
 if(n) {
  tx[0]=cpu_to_le32(n==48?2:n==16?10:7);tx[1]=cpu_to_le32(n);
  if(n==48){tx[2]=cpu_to_le32(2);tx[3]=cpu_to_le32(1);tx[5]=cpu_to_le32(2);}
  if(n==16){tx[2]=cpu_to_le32(addr);tx[3]=cpu_to_le32(len);}
 }
 rc=mhi_queue_buf(m,DMA_FROM_DEVICE,h,SIZE156,MHI_EOT);
 if (!rc && tx)rc=mhi_queue_buf(m,DMA_TO_DEVICE,tx,n,MHI_EOT);
 if(rc){kfree(tx);dev_warn(&m->dev,"THYME156 queue error=%d\n",rc);}
 return;
invalid:
 memzero_explicit(h,bytes);
 dev_warn(&m->dev,"THYME156 invalid step=%u bytes=%u expected=%u\n",s->step,bytes,s->expected);
}
static void thyme_efs_tx(struct mhi_device *m,struct mhi_result *r) {kfree(r->buf_addr);}
static int thyme_efs_probe(struct mhi_device *m,const struct mhi_device_id *id)
{
 struct efs156 *s;
 struct device_node *np;
 void *buf;
 int rc;
 if (!m->mhi_cntrl->fw_image || strcmp(m->mhi_cntrl->fw_image,"qcom/sdx55m/sbl1.mbn")) return -ENODEV;
 buf=devm_kzalloc(&m->dev,SIZE156,GFP_KERNEL);
 s=devm_kzalloc(&m->dev,sizeof(*s),GFP_KERNEL);
 if (!buf || !s) return -ENOMEM;
 s->m=m;s->last=-1;dev_set_drvdata(&m->dev,s);
 INIT_DELAYED_WORK(&s->monitor,monitor156);
 np=of_find_compatible_node(NULL,NULL,"qcom,ext-sdx55m");
 if(np){
  s->err=devm_fwnode_gpiod_get_index(&m->dev,of_fwnode_handle(np),"qcom,mdm2ap-errfatal",0,GPIOD_IN,"thyme-err-in");
  s->status=devm_fwnode_gpiod_get_index(&m->dev,of_fwnode_handle(np),"qcom,mdm2ap-status",0,GPIOD_IN,"thyme-status-in");
  of_node_put(np);
 }
 rc=mhi_prepare_for_transfer(m);
 if (rc) return rc;
 rc=mhi_queue_buf(m,DMA_FROM_DEVICE,buf,SIZE156,MHI_EOT);
 dev_info(&m->dev,"THYME156 EFS queue=%d pins=%d,%d\n",rc,PTR_ERR_OR_ZERO(s->err),PTR_ERR_OR_ZERO(s->status));
 if (rc) mhi_unprepare_from_transfer(m);
 else if(!IS_ERR_OR_NULL(s->err) && !IS_ERR_OR_NULL(s->status)) schedule_delayed_work(&s->monitor,0);
 return rc;
}
static void thyme_efs_remove(struct mhi_device *m) {
 struct efs156 *s=dev_get_drvdata(&m->dev);
 cancel_delayed_work_sync(&s->monitor);mhi_unprepare_from_transfer(m);
}
static const struct mhi_device_id thyme_efs_ids[]={{.chan="EFS"},{}};
static struct mhi_driver thyme_efs_driver={.id_table=thyme_efs_ids,.probe=thyme_efs_probe,.remove=thyme_efs_remove,.ul_xfer_cb=thyme_efs_tx,.dl_xfer_cb=thyme_efs_rx,.driver={.name="thyme-efs"}};
module_mhi_driver(thyme_efs_driver);
MODULE_LICENSE("GPL");
