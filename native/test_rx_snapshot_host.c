/* Real local-controller smoke test, with the camera physically powered off.
 * No camera CSR reads/writes and no transmit context. Explicit invocation only. */
#include "firewire.c"
#include <assert.h>

int main(void) {
    char error[384];
    P1Fw *f = p1_fw_open("/dev/fw0", error, sizeof error);
    if (!f) { fprintf(stderr, "%s\n", error); return 1; }
    if (f->node_id != f->local_node_id) {
        fputs("Refusing a remote FireWire node\n", stderr);
        p1_fw_close(f); return 1;
    }
    uint32_t generation = p1_fw_generation(f), channel = 99;
    if (p1_fw_rx_start(f, 2048, 6277, 1, &channel) < 0) {
        fprintf(stderr, "Host RX start failed: %s\n", p1_fw_error(f));
        p1_fw_close(f); return 1;
    }
    uint8_t payload[2048]; P1Packet packet;
    int received = p1_fw_rx_next(f, payload, sizeof payload, &packet, 100);
    int stopped = p1_fw_rx_stop(f);
    uint32_t after = p1_fw_generation(f);
    p1_fw_close(f);
    assert(received == 0 && stopped == 0 && generation == after);
    printf("PASS: local-only RX 2048x6277 S200 channel=%u; 100ms empty; generation=%u unchanged; STOP and close complete\n",
           channel, generation);
    return 0;
}
