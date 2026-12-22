#include <linux/unaligned.h>
static void qtrace157(struct qrtr_mhi_dev *q, const u8 *b, size_t n, bool tx)
{
 const char *fw=q->mhi_dev->mhi_cntrl->fw_image;
 unsigned int type,h,node,port,len,svc=0,i,id,off;
 int mode=-1,result=-1,error=-1,reg=-1,ps=-1;
 if (!fw || !strstr(fw,"sdx55") || n<16) return;
 if (b[0]==3) {
  h=16+b[3]; type=b[1];len=get_unaligned_le32(b+4);
  node=get_unaligned_le16(b+(tx?12:8));port=get_unaligned_le16(b+(tx?14:10));
 } else if (b[0]==1 && n>=32) {
  h=32;type=get_unaligned_le32(b+4);len=get_unaligned_le32(b+20);
  node=get_unaligned_le32(b+(tx?24:8));port=get_unaligned_le32(b+(tx?28:12));
 } else return;
 if(h>n || len>n-h) return;
 b+=h;
 if(!tx && (type==4 || type==5) && len>=20) {
  svc=get_unaligned_le32(b+4);node=get_unaligned_le32(b+12);port=get_unaligned_le32(b+16);
  if(svc!=1 && svc!=2 && svc!=3 && svc!=11 && svc!=36) return;
  if(!node || !port || port>65535 || node>65535) return;
  for(i=0;i<ARRAY_SIZE(q->peers);i++){
   u64 old=READ_ONCE(q->peers[i]);
   if((old>>16)==(((u64)node<<16)|port) || (!old && type==4)){
    WRITE_ONCE(q->peers[i],type==4?((u64)node<<32)|((u64)port<<16)|svc:0);
    dev_info(q->dev,"THYME157 server action=%u svc=%u instance=%u node=%u port=%u\n",type,svc,get_unaligned_le32(b+8),node,port);
    return;
   }
  }
  return;
 }
 if(type!=1 || len<7 || get_unaligned_le16(b+5)!=len-7) return;
 for(i=0;i<ARRAY_SIZE(q->peers);i++){
  u64 peer=READ_ONCE(q->peers[i]);
  if(peer && (peer>>16)==(((u64)node<<16)|port)){svc=peer&65535;break;}
 }
 id=get_unaligned_le16(b+3);
 if(!((svc==36 && id>=0x22 && id<=0x2b) || (svc==2 && (id==0x2d || id==0x2e || id==1 || id==0x45)) ||
      (svc==3 && (id==0x24 || id==0x4d || id==0x33)) ||
      (svc==1 && (id==0x20 || id==0x22)) ||
      (svc==11 && id==0x2f)))return;
 for(off=7;off+3<=len;){
  int tag=b[off],size=get_unaligned_le16(b+off+1);
  off+=3;
  if(size>len-off)return;
  if(svc==36 && tag==1 && size>=4 && tx && id!=0x24)mode=(int)get_unaligned_le32(b+off);
  if(svc==36 && tag==1 && size==2 && b[0]==4)error=get_unaligned_le16(b+off);
  if(tag==2 && size==4 && b[0]==2){result=get_unaligned_le16(b+off);error=get_unaligned_le16(b+off+2);}
  if(svc==2 && size==1 && ((tag==1 && (id==0x2d || id==0x2e)) || (id==1 && tag==0x14))) mode=b[off];
  if(svc==3 && id==0x24 && tag==1 && size>=5){reg=b[off];ps=b[off+2];}
  off+=size;
 }
 dev_info(q->dev,"THYME157 %s svc=%u id=%x flag=%u txn=%u result=%d error=%d mode=%d reg=%d ps=%d\n",tx?"TX":"RX",svc,id,b[0],get_unaligned_le16(b+1),result,error,mode,reg,ps);
}
