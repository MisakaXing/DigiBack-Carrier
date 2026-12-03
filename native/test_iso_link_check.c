#define LINK_CHECK_TEST
#include "iso_link_check.c"
#include <assert.h>

int main(void) {
    for (uint32_t stride=2048;stride<=4096;stride*=2) {
        size_t bytes=(size_t)stride*LINK_PACKETS,mismatch=SIZE_MAX;
        uint8_t *p=malloc(bytes);assert(p);
        for (size_t i=0;i<bytes;++i) p[i]=pattern_byte((uint32_t)(i/stride),(uint32_t)(i%stride),stride);
        assert(pattern_check(p,bytes,stride,0,&mismatch)==0);
        /* Detect corruption halfway through a packet, reordering and truncation. */
        p[stride/2]^=1;assert(pattern_check(p,bytes,stride,0,&mismatch)<0&&mismatch==stride/2);p[stride/2]^=1;
        assert(pattern_check(p+stride,bytes-stride,stride,0,&mismatch)<0);
        assert(pattern_check(p,bytes-1,stride,0,&mismatch)<0);
        char path[]="/private/tmp/iso-pattern-XXXXXX";int fd=mkstemp(path);assert(fd>=0);
        assert(write(fd,p,bytes)==(ssize_t)bytes);assert(close(fd)==0);
        assert(verify_file(path,stride)==0);
        FILE *extra=fopen(path,"ab");assert(extra);assert(fputc(1,extra)!=EOF);assert(fclose(extra)==0);
        assert(verify_file(path,stride)<0);assert(unlink(path)==0);free(p);
    }
    union {uint64_t align;uint8_t bytes[256];} data={0};
    struct fw_cdev_event_iso_interrupt *e=(void *)data.bytes;
    size_t offset=offsetof(struct fw_cdev_event_iso_interrupt,header);
    uint32_t complete=0,status[32]={0};
    e->closure=LINK_COOKIE;e->type=FW_CDEV_EVENT_ISO_INTERRUPT;e->header_length=8;
    e->header[0]=htonl(0x00111234);e->header[1]=htonl(0x00005678);
    assert(tx_event(data.bytes,offset+8,3,&complete,status)==0&&complete==2&&status[17]==1&&status[0]==1);
    assert(tx_event(data.bytes,offset+7,3,&complete,status)<0&&complete==2);
    e->closure=0;assert(tx_event(data.bytes,offset+8,3,&complete,status)<0);e->closure=LINK_COOKIE;
    e->header_length=7;assert(tx_event(data.bytes,offset+8,3,&complete,status)<0);e->header_length=8;
    complete=127;assert(tx_event(data.bytes,offset+8,3,&complete,status)<0&&complete==127);
    struct fw_cdev_event_bus_reset reset={.type=FW_CDEV_EVENT_BUS_RESET,.generation=3};
    assert(tx_event(&reset,sizeof reset,3,&complete,status)==0);
    reset.generation=4;assert(tx_event(&reset,sizeof reset,3,&complete,status)<0);
    assert(tx_event(&reset,sizeof reset-1,3,&complete,status)<0);
    puts("PASS: deterministic 128-packet 2048/S200 and 4096/S400 data, mid-packet corruption/reordering/truncation/extra-byte rejection, TX bounds/closure/reset handling; no hardware accessed");
}
