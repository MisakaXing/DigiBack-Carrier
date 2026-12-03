/* LeafSDK identity read-property only; no arbitrary CDB or property writes. */
#include <scsi/sg.h>
#include <sys/ioctl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

static int leaf_transfer(int fd, uint8_t cdb[6], int direction,
                         void *bytes, unsigned length, char *error, size_t capacity) {
    uint8_t sense[64]={0};
    sg_io_hdr_t header;
    memset(&header,0,sizeof(header));
    header.interface_id='S';header.dxfer_direction=direction;
    header.cmd_len=6;header.mx_sb_len=sizeof(sense);header.dxfer_len=length;
    header.dxferp=bytes;header.cmdp=cdb;header.sbp=sense;header.timeout=3000;
    if(ioctl(fd,SG_IO,&header)<0) {
        snprintf(error,capacity,"Leaf identity SG_IO: %s",strerror(errno));return -1;
    }
    if(header.status || header.host_status || header.driver_status || header.resid) {
        snprintf(error,capacity,"Leaf identity reply rejected: status=%u host=%u driver=%u residual=%d sense=%02x:%02x:%02x",
                 header.status,header.host_status,header.driver_status,header.resid,
                 sense[0],sense[2],sense[12]);return -1;
    }
    return 0;
}

int p1_leaf_identity_property(int fd,unsigned property,uint8_t reply[64],char *error,size_t capacity) {
    static const char *names[]={"camera_type","serial_revision","camera_body_serial"};
    if(property>=3) {snprintf(error,capacity,"Unknown identity property");return -1;}
    uint8_t request[36]={0};
    memcpy(request+4,names[property],strlen(names[property]));
    uint8_t out_cdb[6]={0x0f,0x11,0,0,36,0};
    uint8_t in_cdb[6]={0x28,0,0,0,64,0};
    if(leaf_transfer(fd,out_cdb,SG_DXFER_TO_DEV,request,sizeof(request),error,capacity))return -1;
    memset(reply,0,64);
    return leaf_transfer(fd,in_cdb,SG_DXFER_FROM_DEV,reply,64,error,capacity);
}
