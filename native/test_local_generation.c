/* Reset events can be withheld while the kernel retries a remote ROM refresh. */
#define ioctl test_ioctl
#define poll test_poll
#define read test_read
#define clock_gettime test_clock_gettime
#include "firewire.c"
#include <assert.h>

static int64_t clock_ms=2000;
static unsigned info_calls,send_calls,live_generation=3,reply_rcode;
static int info_failure, clock_failure;
static unsigned api_version=5;
static uint64_t reply_closure;
int test_clock_gettime(clockid_t clock,struct timespec *t) {
    assert(clock==CLOCK_MONOTONIC);if(clock_failure){errno=EIO;return -1;}t->tv_sec=clock_ms/1000;t->tv_nsec=(clock_ms%1000)*1000000;return 0;
}
int test_ioctl(int fd,unsigned long request,...) {
    assert(fd==55);va_list args;va_start(args,request);void *arg=va_arg(args,void *);va_end(args);
    if(request==FW_CDEV_IOC_GET_INFO) {
        ++info_calls;struct fw_cdev_get_info *i=arg;
        assert(i->rom==0&&i->rom_length==0&&i->bus_reset_closure==1);
        if(info_failure){errno=ENODEV;return -1;}
        i->version=api_version;struct fw_cdev_event_bus_reset *r=(void *)(uintptr_t)i->bus_reset;
        r->generation=live_generation;r->type=FW_CDEV_EVENT_BUS_RESET;return 0;
    }
    assert(request==FW_CDEV_IOC_SEND_REQUEST);++send_calls;
    struct fw_cdev_send_request *q=arg;reply_closure=q->closure;return 0;
}
int test_poll(struct pollfd *p,nfds_t n,int timeout) {
    (void)timeout;assert(n==1);p->revents=POLLIN;return 1;
}
ssize_t test_read(int fd,void *out,size_t capacity) {
    assert(fd==55);struct fw_cdev_event_response r={.type=FW_CDEV_EVENT_RESPONSE,
        .closure=reply_closure,.rcode=reply_rcode,.length=0};
    size_t n=offsetof(struct fw_cdev_event_response,data);assert(capacity>=n);memcpy(out,&r,n);return (ssize_t)n;
}
static uint32_t checked(P1Fw *f) {uint32_t g=0;assert(p1_fw_get_generation(f,&g)==0);return g;}
int main(void) {
    uint32_t g=99;
    P1Fw f={.fd=55,.valid=1,.running=1,.generation=3,.completed=128,.consumed=64};
    /* No reset event is queued, but GET_INFO already reports the new generation. */
    live_generation=4;
    assert(p1_fw_get_generation(&f,&g)==-1&&g==3&&!f.valid&&info_calls==1);
    assert(strstr(f.error,"generation 3 -> 4")&&strstr(f.error,"completed=128 consumed=64"));
    assert(p1_fw_write(&f,0xfffff0015e08,0)==-1&&send_calls==0);

    f=(P1Fw){.fd=55,.valid=1,.running=1,.generation=3};live_generation=3;info_calls=0;
    assert(checked(&f)==3&&f.valid&&info_calls==1);
    for(unsigned i=0;i<100;i++)assert(checked(&f)==3);
    assert(info_calls==1);clock_ms=2099;assert(checked(&f)==3&&info_calls==1);
    clock_ms=2100;assert(checked(&f)==3&&info_calls==2);

    /* Definitive RCODE_GENERATION immediately blocks subsequent restores. */
    reply_rcode=RCODE_GENERATION;send_calls=0;
    assert(p1_fw_write(&f,0xfffff0015e08,0)==-1&&!f.valid&&send_calls==1);
    assert(p1_fw_write(&f,0xfffff0015e04,255)==-1&&send_calls==1);
    assert(p1_fw_get_generation(&f,&g)==-1&&p1_fw_generation(&f)==3);
    /* Busy remains a distinct transaction failure, not a fabricated bus reset. */
    f=(P1Fw){.fd=55,.valid=1,.generation=3};reply_rcode=RCODE_BUSY;
    assert(p1_fw_write(&f,0xfffff0015e08,0)==-1&&f.valid);

    f=(P1Fw){.fd=55,.valid=1,.generation=3};info_failure=1;
    assert(p1_fw_get_generation(&f,&g)==-1&&g==3&&!f.valid);
    assert(strstr(f.error,"GET_INFO local generation")&&!strstr(f.error,"Bus reset"));
    unsigned previous=send_calls;
    assert(p1_fw_write(&f,0xfffff0015e08,0)==-1&&send_calls==previous);
    info_failure=0;clock_failure=1;f=(P1Fw){.fd=55,.valid=1,.generation=3};
    assert(p1_fw_get_generation(&f,&g)==-1&&g==3&&!f.valid);
    assert(strstr(f.error,"monotonic clock")&&!strstr(f.error,"Bus reset"));
    clock_failure=0;api_version=4;f=(P1Fw){.fd=55,.valid=1,.generation=3};
    assert(p1_fw_get_generation(&f,&g)==-1&&g==3&&!f.valid);
    assert(strstr(f.error,"unsupported API version")&&!strstr(f.error,"Bus reset"));
    puts("PASS: delayed reset event detected through local topology; 100ms bound; stale restore rejection; busy is distinct; no camera polling");
}
