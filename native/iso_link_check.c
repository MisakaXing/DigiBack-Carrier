/* Finite true-ISO host-to-host test. No camera CSR, PHY writes, or image decode.
 * Uses the frozen private SCBF bridge for one receiver option; PPB remains stock.
 * Build beside firewire.c/firewire.h/scbf_diagnostic.h from the SCBF kit.
 * TX requires the receiver to have reserved and printed its channel first.
 */
#include "../artifacts/ts1f-single-fill/firewire.c"
#include <dirent.h>
#include <signal.h>
#include <strings.h>

#define LINK_PACKETS 128U
#define LINK_COOKIE UINT64_C(0x5031495445535431)
static volatile sig_atomic_t interrupted;
static void signal_stop(int value) { (void)value; interrupted=1; }

static int queue_transmit(P1Fw *f, struct fw_cdev_queue_iso *q) {
    /* The existing bounded queue helper uses rx_fd; lend the TX fd explicitly.
     * The temporary owner is never closed and holds no independent resources. */
    P1Fw borrowed={.rx_fd=f->fd};
    int result=queue_receive_descriptors(&borrowed,q);
    if (result<0) snprintf(f->error,sizeof f->error,"%s",borrowed.error);
    return result;
}

static uint8_t pattern_byte(uint32_t sequence, uint32_t offset, uint32_t stride) {
    static const uint8_t magic[8]={'P','1','I','T','E','S','T','1'};
    if (offset<8) return magic[offset];
    if (offset<12) return (uint8_t)(sequence>>((11-offset)*8));
    if (offset<16) return (uint8_t)(stride>>((15-offset)*8));
    uint32_t x=sequence*UINT32_C(0x9e3779b9)+offset*UINT32_C(0x85ebca6b);
    x^=x>>16; x*=UINT32_C(0x7feb352d); x^=x>>15;
    return (uint8_t)x;
}
static int pattern_check(const uint8_t *p, size_t n, uint32_t stride,
                         uint32_t first, size_t *mismatch) {
    if (!stride || n%stride) return -1;
    for (size_t i=0;i<n;++i)
        if (p[i]!=pattern_byte(first+(uint32_t)(i/stride),(uint32_t)(i%stride),stride)) {
            *mismatch=i;return -1;
        }
    return 0;
}
/* Linux ABI >=3 returns 4-byte big-endian TX timestamps per completed packet.
 * The upper 16 bits are ABI-invalid: record them, do not promise portable status.
 * A TX completion alone never certifies that the other controller received it. */
static int tx_event(const void *data, size_t size, uint32_t generation,
                    uint32_t *completed, uint32_t status[32]) {
    if (size<offsetof(struct fw_cdev_event_common,type)+sizeof(uint32_t)) return -1;
    const struct fw_cdev_event_common *common=data;
    if (common->type==FW_CDEV_EVENT_BUS_RESET) {
        const struct fw_cdev_event_bus_reset *r=data;
        return size>=sizeof *r && r->generation==generation ? 0 : -1;
    }
    const struct fw_cdev_event_iso_interrupt *e=data;
    const size_t offset=offsetof(struct fw_cdev_event_iso_interrupt,header);
    if (common->type!=FW_CDEV_EVENT_ISO_INTERRUPT || common->closure!=LINK_COOKIE ||
        size<offset || e->header_length%4 || e->header_length>size-offset) return -1;
    uint32_t packets=e->header_length/4;
    if (*completed>LINK_PACKETS || packets>LINK_PACKETS-*completed) return -1;
    for (uint32_t i=0;i<packets;++i) ++status[(load_be32(&e->header[i])>>16)&31];
    *completed+=packets;
    return 0;
}

static int no_camera(void) {
    DIR *directory=opendir("/sys/bus/firewire/devices");
    if (!directory) return -1;
    struct dirent *entry;int result=0;
    while ((entry=readdir(directory))) {
        if (strncmp(entry->d_name,"fw",2) || strchr(entry->d_name,':')) continue;
        char path[512],guid[80];
        if (snprintf(path,sizeof path,"/sys/bus/firewire/devices/%s/guid",entry->d_name)>=(int)sizeof path) {result=-1;break;}
        FILE *f=fopen(path,"r");
        if (!f) {result=-1;break;}
        int ok=fgets(guid,sizeof guid,f)!=NULL;
        if (fclose(f)!=0) ok=0;
        if (!ok || !strncasecmp(guid,"0x00e058",8) || !strncasecmp(guid,"00e058",6)) {result=-1;break;}
    }
    closedir(directory);return result;
}

static int transmit(P1Fw *f, uint32_t stride, uint32_t channel) {
    size_t bytes=(size_t)stride*LINK_PACKETS;
    uint8_t *dma=NULL;uint32_t *packets=NULL;int result=-1,created=0,started=0;
    struct fw_cdev_create_iso_context c={.type=FW_CDEV_ISO_CONTEXT_TRANSMIT,
        .channel=channel,.speed=stride==2048?1:2,.closure=LINK_COOKIE};
    if (ioctl(f->fd,FW_CDEV_IOC_CREATE_ISO_CONTEXT,&c)<0) goto done;
    created=1;
    void *mapping=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_SHARED,f->fd,0);
    if (mapping==MAP_FAILED) goto done;
    dma=mapping;
    for (size_t i=0;i<bytes;++i) dma[i]=pattern_byte((uint32_t)(i/stride),(uint32_t)(i%stride),stride);
    packets=calloc(LINK_PACKETS,sizeof *packets);if (!packets) goto done;
    for (unsigned i=0;i<LINK_PACKETS;++i)
        packets[i]=FW_CDEV_ISO_PAYLOAD_LENGTH(stride)|FW_CDEV_ISO_INTERRUPT|FW_CDEV_ISO_TAG(0)|FW_CDEV_ISO_SY(0);
    struct fw_cdev_queue_iso q={.packets=(uintptr_t)packets,.data=(uintptr_t)dma,
        .size=LINK_PACKETS*sizeof *packets,.handle=c.handle};
    if (queue_transmit(f,&q)<0 || interrupted) goto done;
    struct fw_cdev_start_iso start={.cycle=-1,.handle=c.handle};
    if (ioctl(f->fd,FW_CDEV_IOC_START_ISO,&start)<0) goto done;
    started=1;
    uint32_t count=0,status[32]={0};int64_t now=monotonic_ms();
    if (now<0) goto done;
    int64_t deadline=now+5000;
    while (!interrupted && count<LINK_PACKETS) {
        now=monotonic_ms();if (now<0 || now>=deadline) break;
        union {uint64_t alignment;uint8_t bytes[EVENT_CAPACITY];} event;
        int n=read_event(f,f->fd,event.bytes,sizeof event.bytes,100);
        if (n<0 || (n && tx_event(event.bytes,(size_t)n,f->generation,&count,status)<0)) goto done;
        struct fw_cdev_flush_iso flush={.handle=c.handle};
        if (ioctl(f->fd,FW_CDEV_IOC_FLUSH_ISO,&flush)<0) goto done;
    }
    printf("{\"event\":\"tx_completed\",\"packets\":%u,\"expected\":%u,\"channel\":%u,\"payload\":%u,\"peer_reception_proven\":false,\"upper_timestamp_bits_histogram\":",
           count,LINK_PACKETS,channel,stride);
    mc_histogram(stdout,status,32);puts("}");
    result=count==LINK_PACKETS && !interrupted ? 0 : -1;
done:
    if (started) {
        struct fw_cdev_stop_iso stop={.handle=c.handle};
        if (ioctl(f->fd,FW_CDEV_IOC_STOP_ISO,&stop)<0) result=-1;
    }
    /* Close destroys and synchronizes the context before unmapping the buffer. */
    if (created) {if (close(f->fd)<0) result=-1;f->fd=-1;}
    if (dma && munmap(dma,bytes)<0) result=-1;
    free(packets);return result;
}

static int verify_file(const char *path, uint32_t stride) {
    FILE *f=fopen(path,"rb");if (!f) return -1;
    uint8_t packet[4096];uint32_t count=0;int result=0;size_t mismatch=0;
    while (count<LINK_PACKETS) {
        size_t n=fread(packet,1,stride,f);
        if (n!=stride || pattern_check(packet,n,stride,count,&mismatch)<0) {result=-1;break;}
        ++count;
    }
    if (fgetc(f)!=EOF || ferror(f)) result=-1;
    if (fclose(f)!=0) result=-1;
    printf("{\"event\":\"verify\",\"matched_packets\":%u,\"expected_packets\":%u,\"payload\":%u,\"mismatch_packet\":%u,\"mismatch_byte\":%zu,\"passed\":%s}\n",
           count,LINK_PACKETS,stride,count,mismatch,result?"false":"true");
    return result;
}

static int receive(P1Fw *f, uint32_t stride, const char *directory, int scbf) {
    if (mkdir(directory,0700)<0) return -1;
    if ((scbf?setenv("PHASEONE_SCBF_DIAGNOSTIC_DIR",directory,1):unsetenv("PHASEONE_SCBF_DIAGNOSTIC_DIR"))<0) return -1;
    uint32_t channel=99,slots=stride==2048?6277:11345;
    if (p1_fw_rx_start(f,stride,slots,stride==2048?1:2,&channel)<0) return -1;
    char raw[1024];int output=-1;
    if (scbf) {
        if (snprintf(raw,sizeof raw,"%s/%s.raw",directory,f->mc->stem)>=(int)sizeof raw) return -1;
    } else {
        if (snprintf(raw,sizeof raw,"%s/ppb.raw",directory)>=(int)sizeof raw) return -1;
        output=open(raw,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
        if (output<0) return -1;
    }
    printf("{\"event\":\"rx_ready\",\"mode\":\"%s\",\"channel\":%u,\"payload\":%u,\"packets\":%u,\"generation\":%u,\"wait_seconds\":60}\n",
           scbf?"scbf":"ppb",channel,stride,LINK_PACKETS,f->generation);fflush(stdout);
    uint32_t received=0;int result=0;int64_t now=monotonic_ms(),deadline=now+60000;
    if (now<0) result=-1;
    while (!result && !interrupted) {
        if (scbf && f->mc->completed>=(uint64_t)stride*LINK_PACKETS) break;
        if (!scbf && received==LINK_PACKETS) break;
        now=monotonic_ms();if (now<0 || now>=deadline) {result=-1;break;}
        uint8_t payload[4096];P1Packet packet={0};
        int n=p1_fw_rx_next(f,payload,sizeof payload,&packet,100);
        if (n<0) {result=-1;break;}
        if (!scbf && n) {
            size_t mismatch=0;
            if (packet.length!=stride || pattern_check(payload,packet.length,stride,received,&mismatch)<0) {result=-1;break;}
            if (write(output,payload,packet.length)!=(ssize_t)packet.length) {result=-1;break;}
            ++received;
        }
    }
    if (output>=0 && close(output)<0) result=-1;
    if (p1_fw_rx_stop(f)<0) result=-1;
    if (interrupted) result=-1;
    if (verify_file(raw,stride)<0) result=-1;
    return result;
}

#ifndef LINK_CHECK_TEST
int main(int argc, char **argv) {
    if (argc==4 && !strcmp(argv[1],"verify")) {
        uint32_t stride=(uint32_t)strtoul(argv[3],NULL,10);
        return (stride==2048 || stride==4096) && verify_file(argv[2],stride)==0 ? 0:1;
    }
    if (argc!=6 || strcmp(argv[5],"--run") ||
        (strcmp(argv[1],"tx") && strcmp(argv[1],"rx-ppb") && strcmp(argv[1],"rx-scbf"))) {
        fputs("Usage: iso-link-check {rx-ppb|rx-scbf} /dev/fwLOCAL {2048|4096} /absolute/NEW_DIRECTORY --run\n"
              "       iso-link-check tx /dev/fwLOCAL {2048|4096} RECEIVER_CHANNEL --run\n"
              "       iso-link-check verify FILE {2048|4096}\n"
              "No default hardware action. Connect two controllers, no camera; start RX first. TX completion alone is insufficient.\n",stderr);
        return 2;
    }
    char *end;unsigned long parsed=strtoul(argv[3],&end,10);
    if (*end || (parsed!=2048 && parsed!=4096) || no_camera()<0) {
        fputs("Require checked geometry and no Phase One camera on any enumerated bus\n",stderr);return 1;
    }
    unsigned long channel=0;
    if (!strcmp(argv[1],"tx")) {
        channel=strtoul(argv[4],&end,10);if (!*argv[4] || *end || channel>63) return 2;
    } else if (argv[4][0]!='/') return 2;
    struct sigaction action={.sa_handler=signal_stop};sigemptyset(&action.sa_mask);
    sigaction(SIGINT,&action,NULL);sigaction(SIGTERM,&action,NULL);
    char error[384];P1Fw *f=p1_fw_open(argv[2],error,sizeof error);
    if (!f) {fprintf(stderr,"%s\n",error);return 1;}
    if (f->node_id!=f->local_node_id) {fputs("Require local host cdev\n",stderr);p1_fw_close(f);return 1;}
    int r=!strcmp(argv[1],"tx")?transmit(f,(uint32_t)parsed,(uint32_t)channel):
        receive(f,(uint32_t)parsed,argv[4],!strcmp(argv[1],"rx-scbf"));
    if (r) fprintf(stderr,"Link check failed: %s; errno=%d (%s)\n",p1_fw_error(f),errno,strerror(errno));
    p1_fw_close(f);return r?1:0;
}
#endif
