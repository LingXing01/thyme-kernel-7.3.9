// SPDX-License-Identifier: GPL-2.0
/* Thyme flashless SDX55 boot transport. Only signed RAM firmware is served.
 * Calibration/EFS requests and unknown image IDs stop the transfer.
 */
#include <linux/completion.h>
#include <linux/firmware.h>
#include <linux/mhi.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define RX_SIZE 4096
#define TX_SIZE 65535
struct thyme_sahara {
 struct mhi_device *mdev;
 struct work_struct work;
 struct completion tx_done;
 u8 *rx, *tx;
 size_t rx_size;
 int tx_status;
 bool stopping;
 const struct firmware *fw;
 u32 image;
};
static const char *thyme_image(u32 id)
{
 switch (id) {
 case 6: return "qcom/sdx55m/apps.mbn";
 case 13: return "qcom/sdx55m/qdsp6sw.mbn";
 case 23: return "qcom/sdx55m/aop.mbn";
 case 25: return "qcom/sdx55m/tz.mbn";
 case 29: return "qcom/sdx55m/acdb.mbn";
 case 33: return "qcom/sdx55m/hyp.mbn";
 case 34: return "qcom/sdx55m/multi_image.mbn";
 case 40: return "qcom/sdx55m/apdp.mbn";
 case 41: return "qcom/sdx55m/devcfg.mbn";
 case 42: return "qcom/sdx55m/sec.elf";
 default: return NULL;
 }
}
static int thyme_tx(struct thyme_sahara *s, const void *data, size_t len)
{
 int ret;
 if (READ_ONCE(s->stopping)) return -ESHUTDOWN;
 if (!len || len > TX_SIZE) return -EINVAL;
 memcpy(s->tx, data, len);
 reinit_completion(&s->tx_done);
 s->tx_status = -EINPROGRESS;
 ret = mhi_queue_buf(s->mdev, DMA_TO_DEVICE, s->tx, len, MHI_EOT);
 if (ret) return ret;
 if (!wait_for_completion_timeout(&s->tx_done, msecs_to_jiffies(10000)))
  return -ETIMEDOUT;
 return READ_ONCE(s->stopping) ? -ESHUTDOWN : s->tx_status;
}
static void thyme_work(struct work_struct *work)
{
 struct thyme_sahara *s = container_of(work, struct thyme_sahara, work);
 struct device *dev = &s->mdev->dev;
 __le32 *rx = (__le32 *)s->rx;
 __le32 tx[12] = {};
 u32 cmd, len, id, off, size;
 const char *name;
 int ret = -EINVAL;
 if (READ_ONCE(s->stopping)) return;
 if (s->rx_size < 8) goto stop;
 cmd = le32_to_cpu(rx[0]); len = le32_to_cpu(rx[1]);
 if (len != s->rx_size || len > RX_SIZE) goto stop;
 switch (cmd) {
 case 1:
  if (len != 48 || le32_to_cpu(rx[2]) < 2 || le32_to_cpu(rx[3]) > 2 ||
      le32_to_cpu(rx[5]) > 1) goto stop;
  dev_info(dev, "THYME109 HELLO version=%u compat=%u mode=%u\n",
   le32_to_cpu(rx[2]), le32_to_cpu(rx[3]), le32_to_cpu(rx[5]));
  tx[0]=cpu_to_le32(2); tx[1]=cpu_to_le32(48);
  tx[2]=cpu_to_le32(2); tx[3]=cpu_to_le32(2); tx[5]=rx[5];
  ret=thyme_tx(s,tx,48);
  break;
 case 3:
  if (len != 20) goto stop;
  id=le32_to_cpu(rx[2]); off=le32_to_cpu(rx[3]); size=le32_to_cpu(rx[4]);
  name=thyme_image(id);
  dev_info(dev,"THYME109 READ image=%u offset=%u length=%u\n",id,off,size);
  if (!name) {
   dev_err(dev,"THYME109 stopped: image=%u has no approved RAM image\n",id);
   return;
  }
  if (!s->fw || s->image != id) {
   release_firmware(s->fw); s->fw=NULL;
   ret=request_firmware(&s->fw,name,dev);
   dev_info(dev,"THYME109 request image=%u rc=%d size=%zu\n",id,ret,s->fw?s->fw->size:0);
   if (ret) goto stop;
   s->image=id;
  }
  ret=-EINVAL;
  if (!size || size > 96*1024*1024 || (u64)off+size > s->fw->size) goto stop;
  while (size) {
   u32 chunk=min_t(u32,size,TX_SIZE);
   ret=thyme_tx(s,s->fw->data+off,chunk);
   if (ret) goto stop;
   off+=chunk; size-=chunk;
  }
  break;
 case 4:
  ret=-EINVAL;
  if (len != 16 || le32_to_cpu(rx[3]) || !s->fw ||
      le32_to_cpu(rx[2]) != s->image) goto stop;
  dev_info(dev,"THYME109 END image=%u status=0\n",le32_to_cpu(rx[2]));
  tx[0]=cpu_to_le32(5); tx[1]=cpu_to_le32(8);
  ret=thyme_tx(s,tx,8);
  break;
 case 6:
  if (len != 12) goto stop;
  dev_info(dev,"THYME109 DONE mode=%u\n",le32_to_cpu(rx[2]));
  release_firmware(s->fw); s->fw=NULL; ret=0;
  break;
 case 11:
  if (len != 8) goto stop;
  tx[0]=cpu_to_le32(12); tx[1]=cpu_to_le32(12); tx[2]=0;
  ret=thyme_tx(s,tx,12);
  break;
 default:
  dev_err(dev,"THYME109 unsupported command=%u length=%u\n",cmd,len);
  return;
 }
 if (ret) goto stop;
 if (!READ_ONCE(s->stopping)) {
  ret=mhi_queue_buf(s->mdev,DMA_FROM_DEVICE,s->rx,RX_SIZE,MHI_EOT);
  if (ret) goto stop;
 }
 return;
stop:
 dev_err(dev,"THYME109 transport stopped rc=%d rx_bytes=%zu\n",ret,s->rx_size);
}
static void thyme_ul(struct mhi_device *mdev, struct mhi_result *result)
{
 struct thyme_sahara *s=dev_get_drvdata(&mdev->dev);
 s->tx_status=result->transaction_status;
 complete(&s->tx_done);
}
static void thyme_dl(struct mhi_device *mdev, struct mhi_result *result)
{
 struct thyme_sahara *s=dev_get_drvdata(&mdev->dev);
 if (READ_ONCE(s->stopping)) return;
 if (result->transaction_status) {
  dev_err(&mdev->dev,"THYME109 RX rc=%d\n",result->transaction_status);
  return;
 }
 s->rx_size=result->bytes_xferd;
 schedule_work(&s->work);
}
static int thyme_probe(struct mhi_device *mdev, const struct mhi_device_id *id)
{
 struct thyme_sahara *s;
 int ret;
 if (!mdev->mhi_cntrl->fw_image ||
     strcmp(mdev->mhi_cntrl->fw_image,"qcom/sdx55m/sbl1.mbn")) return -ENODEV;
 s=devm_kzalloc(&mdev->dev,sizeof(*s),GFP_KERNEL);
 if (!s) return -ENOMEM;
 s->rx=devm_kmalloc(&mdev->dev,RX_SIZE,GFP_KERNEL);
 s->tx=devm_kmalloc(&mdev->dev,TX_SIZE,GFP_KERNEL);
 if (!s->rx || !s->tx) return -ENOMEM;
 s->mdev=mdev; init_completion(&s->tx_done); INIT_WORK(&s->work,thyme_work);
 dev_set_drvdata(&mdev->dev,s);
 ret=mhi_prepare_for_transfer(mdev);
 dev_info(&mdev->dev,"THYME109 SAHARA prepare rc=%d\n",ret);
 if (ret) return ret;
 ret=mhi_queue_buf(mdev,DMA_FROM_DEVICE,s->rx,RX_SIZE,MHI_EOT);
 if (ret) mhi_unprepare_from_transfer(mdev);
 return ret;
}
static void thyme_remove(struct mhi_device *mdev)
{
 struct thyme_sahara *s=dev_get_drvdata(&mdev->dev);
 WRITE_ONCE(s->stopping,true); complete_all(&s->tx_done);
 cancel_work_sync(&s->work); mhi_unprepare_from_transfer(mdev);
 release_firmware(s->fw);
}
static const struct mhi_device_id thyme_ids[]={ {.chan="SAHARA"}, {} };
MODULE_DEVICE_TABLE(mhi,thyme_ids);
static struct mhi_driver thyme_driver={
 .id_table=thyme_ids,.probe=thyme_probe,.remove=thyme_remove,
 .ul_xfer_cb=thyme_ul,.dl_xfer_cb=thyme_dl,
 .driver={.name="thyme_sahara"},
};
module_mhi_driver(thyme_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Thyme SDX55 signed RAM firmware transport");

