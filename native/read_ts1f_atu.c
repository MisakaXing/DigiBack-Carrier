/* Explicit read-only DWC unrolled iATU snapshot, after DT/resource validation.
 * RK3566 observed DBI=0x3c0000000, size=4MiB, ATU offset=3MiB, 8 OB/8 IB.
 * No viewport writes, no probing of unknown/reserved registers, no camera I/O. */
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void) {
    const uint64_t physical=UINT64_C(0x3c0300000);
    const unsigned offsets[]={0,4,8,12,16,20,24,32};
    const char *names[]={"ctrl1","ctrl2","base_lo","base_hi","limit_lo","target_lo","target_hi","limit_hi"};
    int fd=open("/dev/mem",O_RDONLY|O_SYNC|O_CLOEXEC);
    if(fd<0){perror("open /dev/mem");return 1;}
    void *map=mmap(NULL,4096,PROT_READ,MAP_SHARED,fd,(off_t)physical);
    if(map==MAP_FAILED){perror("mmap defined iATU region");close(fd);return 1;}
    volatile const uint32_t *registers=map;
    printf("{\"read_only\":true,\"atu_physical\":\"0x%llx\",\"regions\":[",(unsigned long long)physical);
    for(unsigned i=0;i<8;++i)for(unsigned direction=0;direction<2;++direction){
        unsigned base=i*0x200+direction*0x100;
        printf("%s{\"index\":%u,\"direction\":\"%s\"",i||direction?",":"",i,direction?"inbound":"outbound");
        for(unsigned r=0;r<sizeof offsets/sizeof offsets[0];++r)
            printf(",\"%s\":%u",names[r],registers[(base+offsets[r])/4]);
        printf("}");
    }
    puts("]}");
    int rc=munmap(map,4096);
    if(close(fd)<0)rc=-1;
    return rc<0;
}
