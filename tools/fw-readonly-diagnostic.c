/* Compare hardware-served bus ROM with Phase One firmware CSR reads.
 * Build on Linux with -I native tools/fw-readonly-diagnostic.c native/firewire.c.
 * All transactions are quadlet READ requests; no reset, ISO or register writes.
 */
#include "firewire.h"
#include <stdio.h>
int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: fw-readonly-diagnostic /dev/fwN\n"); return 2; }
    char error[384];
    P1Fw *fw = p1_fw_open(argv[1], error, sizeof error);
    if (!fw) { fprintf(stderr, "open failed: %s\n", error); return 1; }
    const struct {const char *name; uint64_t address;} reads[] = {
        {"bus_rom_header", UINT64_C(0xfffff0000400)},
        {"bus_rom_guid_low", UINT64_C(0xfffff0000410)},
        {"bus_cycle_time", UINT64_C(0xfffff0000200)},
        {"lightphase_cap44", UINT64_C(0xfffff0016244)},
        {"lightphase_ts_enable", UINT64_C(0xfffff0015e08)}
    };
    printf("device=%s generation=%u\n", argv[1], p1_fw_generation(fw));
    unsigned success = 0;
    for (unsigned i = 0; i < sizeof reads / sizeof reads[0]; ++i) {
        uint32_t value = 0;
        int result = p1_fw_read(fw, reads[i].address, &value);
        if (result == 0) {
            printf("%s address=%012llx value=%08x\n", reads[i].name,
                (unsigned long long)reads[i].address, value); ++success;
        } else printf("%s error=%s\n", reads[i].name, p1_fw_error(fw));
        fflush(stdout);
    }
    p1_fw_close(fw);
    return success == sizeof reads / sizeof reads[0] ? 0 : 1;
}
