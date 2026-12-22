#include <linux/qrtr.h>
#include <linux/delay.h>
static void ask158(struct qrtr_mhi_dev *q, unsigned int svc,u16 id,int cfg,const u8 *key,u8 keylen)
{
 struct sockaddr_qrtr dst={.sq_family=AF_QIPCRTR},src={};
 struct socket *sock;
 struct msghdr msg={.msg_name=&dst,.msg_namelen=sizeof(dst)};
 u8 req[150]={0,1,0,(u8)id,0,0,0,1,4,0,(u8)cfg,0,0,0,16,4,0,1,0,0,0};
 struct kvec vec={req,svc==36?21:7};
 int i,rc;
 u8 *rx;
 for(i=0;i<ARRAY_SIZE(q->peers);i++){
  u64 peer=READ_ONCE(q->peers[i]);
  if((peer&65535)==svc){dst.sq_node=peer>>32;dst.sq_port=(peer>>16)&65535; break;}
 }
 if(!dst.sq_port){dev_info(q->dev,"THYME158 no peer svc=%u\n",svc);return;}
 rc=sock_create_kern(&init_net,AF_QIPCRTR,SOCK_DGRAM,0,&sock);
 if(rc){dev_info(q->dev,"THYME158 socket error=%d\n",rc);return;}
 rx=kmalloc(4096,GFP_KERNEL);
 if(!rx)goto done;
 if (svc==36 && id==0x28) {
  if(!key || !keylen || keylen>120)goto done;
  req[8]=5+keylen;memset(req+14,0,sizeof(req)-14);req[14]=keylen;
  memcpy(req+15,key,keylen);req[15+keylen]=16;req[16+keylen]=4;
  req[17+keylen]=0;req[18+keylen]=2;
  vec.iov_len=22+keylen;
 }
 if ((svc==3 || svc==1) && cfg>=0) {
  u8 bind_req[]={0,2,0,0x45,0,4,0,1,1,0,(u8)cfg};
  u8 wb[]={0,2,0,0xaf,0,7,0,1,4,0,(u8)(cfg+1),0,0,0};
  struct kvec bv={svc==1?wb:bind_req,svc==1?sizeof(wb):sizeof(bind_req)};
  int ok=0;
  rc=kernel_sendmsg(sock,&msg,&bv,1,bv.iov_len);
  if(rc<0)goto done;
  for(int j=0;j<35;j++){
   struct msghdr rm={.msg_name=&src,.msg_namelen=sizeof(src)};
   struct kvec rv={rx,4096};
   rc=kernel_recvmsg(sock,&rm,&rv,1,4096,MSG_DONTWAIT);
   if(rc==-EAGAIN){msleep(20);continue;}
   if(rc<14 || src.sq_node!=dst.sq_node || src.sq_port!=dst.sq_port || rx[0]!=2 || get_unaligned_le16(rx+1)!=2 || get_unaligned_le16(rx+3)!=(svc==1?0xaf:0x45) || rx[7]!=2 || get_unaligned_le16(rx+8)!=4)continue;
   dev_info(q->dev,"THYME171 bind svc=%u sub=%d res=%u err=%u\n",svc,cfg,get_unaligned_le16(rx+10),get_unaligned_le16(rx+12));
   ok=get_unaligned_le16(rx+10)==0;break;
  }
  if(!ok){dev_info(q->dev,"THYME169 no bind sub=%d rc=%d\n",cfg,rc);goto done;}
  msg=(struct msghdr){.msg_name=&dst,.msg_namelen=sizeof(dst)};
 }
 req[5]=vec.iov_len-7;
 rc=kernel_sendmsg(sock,&msg,&vec,1,vec.iov_len);
 if(rc<0){dev_info(q->dev,"THYME158 send error=%d\n",rc);goto done;}
 for(i=0;i<80;i++){
  const u8 *selected=NULL;
  int total=-1,dsds=-1;
  u32 ver=0;
  int off,res=-1,err=-1,mode=-1,reason=-1,restrict_hw=-1,legacy=-1,lte=-1,ext=-1,nr=-1,active=-1,pending=-1;
  msg=(struct msghdr){.msg_name=&src,.msg_namelen=sizeof(src)};
  vec=(struct kvec){rx,4096};
  rc=kernel_recvmsg(sock,&msg,&vec,1,4096,MSG_DONTWAIT);
  if(rc==-EAGAIN){msleep(20);continue;}
  if(rc<0) break;
  if(rc<7 || src.sq_node!=dst.sq_node || src.sq_port!=dst.sq_port || get_unaligned_le16(rx+3)!=id ||
     get_unaligned_le16(rx+5)!=rc-7 || (rx[0]!=2 && rx[0]!=4)) continue;
  for(off=7;off+3<=rc;){
   int tag=rx[off],size=get_unaligned_le16(rx+off+1);
   const u8 *v=rx+off+3;
   off+=3;
   if(size>rc-off)break;
   if(tag==2 && size==4 && rx[0]==2){res=get_unaligned_le16(v);err=get_unaligned_le16(v+2);}
   if(svc==1 && id==0x22 && rx[0]==2 && tag==1 && size>=1)
    dev_info(q->dev,"THYME171 WDS sub=%d connection=%u\n",cfg,v[0]);
   if(svc==3 && id==0x24 && tag==1 && size>=5)
    dev_info(q->dev,"THYME169 NAS sub=%d reg=%u cs=%u ps=%u network=%u count=%u rat=%u\n",cfg,v[0],v[1],v[2],v[3],v[4],size>5?v[5]:0);
   if(svc==11 && id==0x2f && tag==16 && size>=9)
    dev_info(q->dev,"THYME168 UIM cards=%u primary=%u secondary=%u\n",v[8],get_unaligned_le16(v),get_unaligned_le16(v+4));
   if(svc==3 && rx[0]==2 && get_unaligned_le16(rx+1)==1){
    if(id==0x31 && tag==1 && size>=1)
     dev_info(q->dev,"THYME170 RF sub=%d count=%u rat=%d band=%d\n",cfg,v[0],size>=6&&v[0]?v[1]:-1,size>=6&&v[0]?get_unaligned_le16(v+2):-1);
    if(id==0x34){
     if((tag==16||tag==22)&&size==1)dev_info(q->dev,"THYME170 pref sub=%d tag=%x val=%u\n",cfg,tag,v[0]);
     if((tag==17||tag==34)&&size==2)dev_info(q->dev,"THYME170 pref sub=%d tag=%x mask=%x\n",cfg,tag,get_unaligned_le16(v));
     if(tag==21 && size==8)dev_info(q->dev,"THYME170 pref sub=%d lteBands=%u\n",cfg,hweight64(get_unaligned_le64(v)));
     if((tag==24||tag==29)&&size==4)dev_info(q->dev,"THYME170 pref sub=%d tag=%x val=%u\n",cfg,tag,get_unaligned_le32(v));
    }
    if(id==0x4d){
     if(((tag>=18 && tag<=20)||tag==0x4a) && size>=3)dev_info(q->dev,"THYME170 service sub=%d tag=%x status=%u true=%u preferred=%u\n",cfg,tag,v[0],v[1],v[2]);
     if((tag==25||tag==0x4b) && size>=19)dev_info(q->dev,"THYME171 sys tag=%x sub=%d domain=%d capability=%d forbidden=%d rejectDomain=%d rejectCause=%d\n",tag,cfg,v[0]?v[1]:-1,v[2]?v[3]:-1,v[6]?v[7]:-1,v[16]?v[17]:-1,v[16]?v[18]:-1);
     if(tag==39 && size==4)dev_info(q->dev,"THYME170 SIM sub=%d rejectState=%u\n",cfg,get_unaligned_le32(v));
    }
    if(id==0x4f){
     if((tag==18||tag==19)&&size>=1)dev_info(q->dev,"THYME170 signal sub=%d tag=%x rssi=%d\n",cfg,tag,(s8)v[0]);
     if(tag==20&&size>=6)dev_info(q->dev,"THYME170 signal sub=%d LTE rssi=%d rsrq=%d rsrp=%d snr=%d\n",cfg,(s8)v[0],(s8)v[1],(s16)get_unaligned_le16(v+2),(s16)get_unaligned_le16(v+4));
     if(tag==23&&size>=4)dev_info(q->dev,"THYME170 signal sub=%d NR rsrp=%d snr=%d\n",cfg,(s16)get_unaligned_le16(v),(s16)get_unaligned_le16(v+2));
    }
   }
   if(svc==2 && id==0x2d){
    if(tag==1 && size==1) mode=v[0];
    if(tag==16 && size==2)reason=get_unaligned_le16(v);
    if(tag==17 && size==1)restrict_hw=v[0];
   }
   if(svc==2 && id==0x45){
    if(tag==1 && size==8)legacy=hweight64(get_unaligned_le64(v));
    if(tag==16 && size==8)lte=hweight64(get_unaligned_le64(v));
    if(tag==18 && size>=2)ext=get_unaligned_le16(v);
    if(tag==19 && size>=2)nr=get_unaligned_le16(v);
   }
   if(svc==36 && rx[0]==4){
    if(tag==1 && size==2)err=get_unaligned_le16(v);
    if(id==0x22 && tag==17 && size>0 && size==1+v[0]){
     static const char path[]="/data/vendor/modem_config/mcfg_hw/generic/common/SDX55/FUSION/LA/DSDS/mcfg_hw.mbn";
     active=v[0];selected=v+1;
     if(!cfg)dsds=(active==sizeof(path)-1 && !memcmp(selected,path,active));
    }
    if(id==0x28 && tag==17 && size==4)total=get_unaligned_le32(v);
    if(id==0x28 && tag==19 && size==4)ver=get_unaligned_le32(v);
    if(id==0x22 && tag==18 && size>0)pending=v[0];
   }
   off+=size;
  }
  dev_info(q->dev,"THYME158 svc=%u id=%x flag=%u cfg=%d result=%d error=%d mode=%d reason=%d hwlock=%d bands=%d lte=%d ext=%d nr=%d activeLen=%d pendingLen=%d\n",svc,id,rx[0],cfg,res,err,mode,reason,restrict_hw,legacy,lte,ext,nr,active,pending);
  if(svc==36 && rx[0]==4 && !err){
   if(id==0x22 && selected && active>0 && active<=120){
    dev_info(q->dev,"THYME160 PDC cfg=%d dsdsMatch=%d\n",cfg,dsds);
    ask158(q,36,0x28,cfg,selected,active);
   } else if(id==0x28)
    dev_info(q->dev,"THYME160 PDC cfg=%d size=%d version=%x\n",cfg,total,ver);
  }
  if(svc!=36 || rx[0]==4 || res==1)goto done;
 }
 dev_info(q->dev,"THYME158 no final reply svc=%u id=%x rc=%d\n",svc,id,rc);
done:
 kfree_sensitive(rx);
 sock_release(sock);
}
static void check158(struct work_struct *work)
{
 struct qrtr_mhi_dev *q=container_of(to_delayed_work(work),struct qrtr_mhi_dev,diag);
 ask158(q,2,0x2d,-1,NULL,0);
 ask158(q,2,0x45,-1,NULL,0);
 ask158(q,3,0x24,1,NULL,0);
 ask158(q,3,0x24,0,NULL,0);
 ask158(q,11,0x2f,-1,NULL,0);
 if(q->round>=2){
  ask158(q,1,0x22,1,NULL,0);
  ask158(q,3,0x4d,0,NULL,0);
  ask158(q,3,0x34,1,NULL,0);
  ask158(q,3,0x4d,1,NULL,0);
  ask158(q,3,0x31,1,NULL,0);
  ask158(q,3,0x4f,1,NULL,0);
 }
 if(q->round<3){
 ask158(q,36,0x22,0,NULL,0);
 ask158(q,36,0x22,1,NULL,0);
 }
 if(++q->round<20)schedule_delayed_work(&q->diag,msecs_to_jiffies(q->round<3?55000:22000));
}
