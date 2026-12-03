/* Explicit host-only MC smoke test. Compile with the isolated MC bridge.
 * Camera stays powered off; no camera CSR or transmit operation is used. */
#include "firewire.c"
#include <assert.h>
#ifndef P1_MC_DIAGNOSTIC_H
#error "This test requires the isolated MC diagnostic bridge"
#endif

int main(void) {
    const char *directory = getenv("PHASEONE_MC_DIAGNOSTIC_DIR");
    if (!directory || !*directory) {
        fputs("Explicit diagnostic evidence directory required\n", stderr); return 1;
    }
    char error[384];
    P1Fw *f = p1_fw_open("/dev/fw0", error, sizeof error);
    if (!f) { fprintf(stderr, "%s\n", error); return 1; }
    if (f->node_id != f->local_node_id) {
        fputs("Refusing a remote node\n", stderr); p1_fw_close(f); return 1;
    }
    uint32_t generation = p1_fw_generation(f), channel = 99;
    if (p1_fw_rx_start(f, 2048, 6277, 1, &channel)<0) {
        fprintf(stderr,"MC start: %s\n",p1_fw_error(f)); p1_fw_close(f); return 1;
    }
    assert(f->mc && f->dma_bytes==MC_CAPACITY);
    uint8_t bytes[2048]; P1Packet packet;
    int received = p1_fw_rx_next(f, bytes, sizeof bytes, &packet, 100);
    int stopped = p1_fw_rx_stop(f);
    uint32_t after = p1_fw_generation(f);
    p1_fw_close(f);
    assert(received==0 && stopped==0 && generation==after);
    printf("PASS: local MC/all channels, channel=%u IRM; 100ms empty; generation=%u unchanged; STOP/final flush/close; no camera or image packet\n",channel,generation);
    return 0;
}
