#define ioctl test_ioctl
#define poll test_poll
#define read test_read
#include "firewire.c"
#include <assert.h>
static int flushed, failure;
int test_ioctl(int fd,unsigned long request,...) {
    assert(fd==55&&request==FW_CDEV_IOC_FLUSH_ISO);
    if(failure){errno=EIO;return -1;}
    flushed=1;return 0;
}
int test_poll(struct pollfd *p,nfds_t n,int timeout) {
    (void)timeout;assert(n==1);
    p->revents=flushed?POLLIN:0;return flushed;
}
ssize_t test_read(int fd,void *out,size_t size) {
    assert(fd==55);
    union {uint64_t align;uint8_t bytes[128];} u={0};
    struct fw_cdev_event_iso_interrupt *e=(void*)u.bytes;
    e->closure=RX_COOKIE;e->type=FW_CDEV_EVENT_ISO_INTERRUPT;e->header_length=8;
    uint32_t h=htonl((4u<<16)|(2u<<8)|(TCODE_STREAM_DATA<<4));
    memcpy(e->header,&h,4);
    size_t length=offsetof(struct fw_cdev_event_iso_interrupt,header)+8;
    assert(size>=length);memcpy(out,u.bytes,length);flushed=0;return length;
}
int main(void) {
    P1Packet storage[1], packet;uint8_t dma[4]={1,2,3,4},out[4]={0};
    P1Fw f={.rx_fd=55,.valid=1,.running=1,.poll_completions=1,.stride=4,
        .slots=1,.channel=2,.dma=dma,.packets=storage};
    assert(p1_fw_rx_next(&f,out,4,&packet,100)==1&&!memcmp(out,dma,4));
    f.completed=f.consumed=0;failure=1;
    assert(p1_fw_rx_next(&f,out,4,&packet,100)==-1&&strstr(f.error,"FLUSH_ISO"));
    f.poll_completions=0;
    assert(p1_fw_rx_next(&f,out,4,&packet,0)==0&&!flushed);
    puts("PASS: missing completion interrupt, cdev flush failure, default polling disabled");
}
