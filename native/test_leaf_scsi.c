/* Exercise real sg_io_hdr_t setup with a mocked ioctl, no device access. */
#include <assert.h>
#include <stdarg.h>
#define ioctl test_ioctl
#include "leaf_scsi.c"
#undef ioctl
static unsigned calls;
static int failure;
int test_ioctl(int fd,unsigned long request,...) {
    (void)fd;assert(request==SG_IO);
    va_list args;va_start(args,request);sg_io_hdr_t *h=va_arg(args,sg_io_hdr_t*);va_end(args);
    assert(h->interface_id=='S'&&h->cmd_len==6&&h->timeout==3000);
    if(calls++%2==0) {
        const uint8_t cdb[]={0x0f,0x11,0,0,36,0};assert(memcmp(h->cmdp,cdb,6)==0);
        assert(h->dxfer_direction==SG_DXFER_TO_DEV&&h->dxfer_len==36);
        const uint8_t *p=h->dxferp;assert(p[0]==0&&p[1]==0&&p[2]==0&&p[3]==0);
        assert(strcmp((char*)p+4,"camera_type")==0||strcmp((char*)p+4,"serial_revision")==0||strcmp((char*)p+4,"camera_body_serial")==0);
    } else {
        const uint8_t cdb[]={0x28,0,0,0,64,0};assert(memcmp(h->cmdp,cdb,6)==0);
        assert(h->dxfer_direction==SG_DXFER_FROM_DEV&&h->dxfer_len==64);
        memcpy((uint8_t*)h->dxferp+32,"AT80",4);
    }
    if(failure==1){errno=EIO;return -1;}
    if(failure==2)h->status=2;
    if(failure==3)h->host_status=1;
    if(failure==4)h->driver_status=1;
    if(failure==5)h->resid=1;
    return 0;
}
int main(void) {
    uint8_t reply[64];char error[512];
    for(unsigned p=0;p<3;++p){calls=0;failure=0;assert(p1_leaf_identity_property(-1,p,reply,error,sizeof(error))==0);assert(calls==2&&memcmp(reply+32,"AT80",4)==0);}
    for(failure=1;failure<=5;++failure){calls=0;assert(p1_leaf_identity_property(-1,0,reply,error,sizeof(error))<0);assert(calls==1);}
    calls=0;assert(p1_leaf_identity_property(-1,99,reply,error,sizeof(error))<0);assert(calls==0);
    puts("{\"passed\":true,\"identity_properties\":3,\"error_paths\":5,\"no_device_access\":true}");return 0;
}
