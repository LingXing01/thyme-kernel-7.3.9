#include <linux/qrtr.h>
#include <linux/delay.h>
static void ask158(struct qrtr_mhi_dev *q, unsigned int svc,u16 id,int cfg)
{
 struct sockaddr_qrtr dst={.sq_family=AF_QIPCRTR},src={};
 struct socket *sock;
 struct msghdr msg={.msg_name=&dst,.msg_namelen=sizeof(dst)};
 u8 req[21]={0,1,0,(u8)id,0,0,0,1,4,0,(u8)cfg,0,0,0,16,4,0,1,0,0,0};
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
 req[5]=vec.iov_len-7;
 rc=kernel_sendmsg(sock,&msg,&vec,1,vec.iov_len);
 if(rc<0){dev_info(q->dev,"THYME158 send error=%d\n",rc);goto done;}
 for(i=0;i<80;i++){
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
    if(tag==17 && size>0)active=v[0];
    if(tag==18 && size>0)pending=v[0];
   }
   off+=size;
  }
  dev_info(q->dev,"THYME158 svc=%u id=%x flag=%u cfg=%d result=%d error=%d mode=%d reason=%d hwlock=%d bands=%d lte=%d ext=%d nr=%d activeLen=%d pendingLen=%d\n",svc,id,rx[0],cfg,res,err,mode,reason,restrict_hw,legacy,lte,ext,nr,active,pending);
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
 ask158(q,2,0x2d,-1);
 ask158(q,2,0x45,-1);
 ask158(q,36,0x22,0);
 ask158(q,36,0x22,1);
 if(++q->round<3)schedule_delayed_work(&q->diag,msecs_to_jiffies(55000));
}
