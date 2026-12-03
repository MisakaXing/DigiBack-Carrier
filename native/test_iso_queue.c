/* Verify actual RX queue retry logic with cdev return values, without hardware. */
#define ioctl test_ioctl
#include "firewire.c"
#include <assert.h>
static unsigned calls, mode;
int test_ioctl(int fd,unsigned long request,...) {
    (void)fd;assert(request==FW_CDEV_IOC_QUEUE_ISO);
    va_list args;va_start(args,request);
    struct fw_cdev_queue_iso *q=va_arg(args,void *);va_end(args);++calls;
    if(mode==1){q->size+=4;return 0;}
    if(mode==2){q->size=3;return 0;}
    if(mode==3){errno=EIO;return -1;}
    if(mode==4)return 0;
    if(calls<=3)return 0; /* asynchronous DMA pool expansion */
    q->size-=4;q->packets+=4;q->data+=2048;return 1;
}
int main(void) {
    P1Fw f={.rx_fd=9};struct fw_cdev_queue_iso q={.size=12};
    assert(queue_receive_descriptors(&f,&q)==0&&q.size==0&&calls==6);
    for(mode=1;mode<=4;++mode){
        q.size=12;calls=0;
        assert(queue_receive_descriptors(&f,&q)==-1);
        if(mode==4)assert(strstr(f.error,"stalled"));
    }
    puts("PASS: partial ISO queue, temporary zero progress, invalid remainders, ioctl errors, bounded stall");
}
