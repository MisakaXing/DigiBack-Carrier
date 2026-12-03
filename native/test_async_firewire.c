/* Offline cdev incoming-request framing and acknowledgement tests. No device IO. */
#define ioctl test_ioctl
#include "firewire.c"
#include <assert.h>
static unsigned replies;static struct fw_cdev_send_response last_reply;
int test_ioctl(int fd,unsigned long request,...) {
    (void)fd;assert(request==FW_CDEV_IOC_SEND_RESPONSE);
    va_list args;va_start(args,request);last_reply=*(struct fw_cdev_send_response *)va_arg(args,void *);va_end(args);
    ++replies;return 0;
}
int main(void) {
    P1Fw f={.fd=-1,.rx_fd=-1,.async_fd=-1,.valid=1,.generation=7,.card=1,
        .node_id=0xffc1,.local_node_id=0xffc0,.async_offset=0x100000000ULL,.async_length=64};
    union {uint64_t align;uint8_t bytes[128];} u={0};
    struct fw_cdev_event_request2 *e=(void *)u.bytes;
    *e=(struct fw_cdev_event_request2){.type=FW_CDEV_EVENT_REQUEST2,.tcode=TCODE_WRITE_BLOCK_REQUEST,
        .closure=UINT64_C(0x50314153594e4352),.source_node_id=0xffc1,.destination_node_id=0xffc0,
        .card=1,.generation=7,.offset=f.async_offset+4,.length=4,.handle=77};
    memcpy(e->data,"abcd",4);uint8_t out[64]={0};P1AsyncPacket m={0};
    size_t n=offsetof(struct fw_cdev_event_request2,data)+4;
    assert(async_request(&f,e,n,out,sizeof out,&m)==1);
    assert(replies==1&&last_reply.handle==77&&last_reply.rcode==RCODE_COMPLETE&&last_reply.length==0);
    assert(!memcmp(out,"abcd",4)&&m.offset==f.async_offset+4&&m.generation==7);
    e->source_node_id=0xffc2;
    assert(async_request(&f,e,n,out,sizeof out,&m)==-1&&last_reply.rcode==RCODE_ADDRESS_ERROR);
    e->source_node_id=0xffc1;e->tcode=TCODE_READ_QUADLET_REQUEST;
    assert(async_request(&f,e,n,out,sizeof out,&m)==-1&&last_reply.rcode==RCODE_TYPE_ERROR);
    e->tcode=TCODE_WRITE_BLOCK_REQUEST;e->offset=f.async_offset+62;
    assert(async_request(&f,e,n,out,sizeof out,&m)==-1&&last_reply.rcode==RCODE_ADDRESS_ERROR);
    e->offset=f.async_offset+4;
    assert(async_request(&f,e,n-1,out,sizeof out,&m)==-1&&last_reply.rcode==RCODE_ADDRESS_ERROR);
    unsigned before=replies;
    assert(async_request(&f,e,offsetof(struct fw_cdev_event_request2,data)-1,out,sizeof out,&m)==-1&&replies==before);
    e->generation=8;
    assert(async_request(&f,e,n,out,sizeof out,&m)==-1&&last_reply.rcode==RCODE_ADDRESS_ERROR);
    puts("PASS: async write data, response handle, peer/generation/type/bounds/truncation rejection");
}
