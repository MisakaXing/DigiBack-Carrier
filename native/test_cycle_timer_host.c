/* Read-only local controller timer sampling through the target's cdev ABI.
 * No camera CSR, PHY request, context, or register write. Not a wire capture. */
#define _POSIX_C_SOURCE 200809L
#include <linux/firewire-cdev.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int main(void) {
    int fd = open("/dev/fw0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("open local fw0"); return 1; }
    const struct timespec pause = {.tv_nsec=250000000};
    puts("[");
    for (unsigned i=0; i<5; ++i) {
        struct fw_cdev_get_cycle_timer2 t = {.clk_id=CLOCK_MONOTONIC_RAW};
        if (ioctl(fd, FW_CDEV_IOC_GET_CYCLE_TIMER2, &t) < 0) {
            perror("GET_CYCLE_TIMER2"); close(fd); return 1;
        }
        uint32_t seconds=t.cycle_timer>>25, count=(t.cycle_timer>>12)&0x1fff,
                 offset=t.cycle_timer&0xfff;
        printf("%s{\"system_seconds\":%lld,\"system_nanoseconds\":%d,\"raw\":%u,\"cycle_seconds\":%u,\"cycle_count\":%u,\"cycle_offset\":%u}",
               i?",\n":"", (long long)t.tv_sec,t.tv_nsec,t.cycle_timer,seconds,count,offset);
        if (i<4 && nanosleep(&pause, NULL)<0) { perror("sample wait"); close(fd); return 1; }
    }
    puts("\n]");
    return close(fd)<0;
}
