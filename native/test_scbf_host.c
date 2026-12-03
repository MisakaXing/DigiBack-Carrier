/* Explicit local-controller smoke test for the private SCBF trial module.
 * Camera power must remain off. Never reads/writes a remote camera CSR. */
#include "../artifacts/ts1f-single-fill/firewire.c"

int main(void) {
    const char *directory = getenv("PHASEONE_SCBF_DIAGNOSTIC_DIR");
    if (!directory || !*directory) {
        fputs("Explicit private diagnostic evidence directory required\n", stderr);
        return 1;
    }
    char error[384];
    P1Fw *f = p1_fw_open("/dev/fw0", error, sizeof error);
    if (!f) { fprintf(stderr, "%s\n", error); return 1; }
    if (f->node_id != f->local_node_id) {
        fputs("Refusing a remote FireWire node\n", stderr);
        p1_fw_close(f); return 1;
    }
    uint32_t generation = p1_fw_generation(f), channel = 99;
    if (p1_fw_rx_start(f, 2048, 6277, 1, &channel) < 0) {
        fprintf(stderr,"SCBF host start: %s\n",p1_fw_error(f));
        p1_fw_close(f); return 1;
    }
    if (!f->mc || f->dma_bytes != 16U*1024U*1024U) {
        fputs("SCBF private context or mapping mismatch\n",stderr);
        p1_fw_rx_stop(f);p1_fw_close(f);return 1;
    }
    uint8_t bytes[2048]; memset(bytes, 0x37, sizeof bytes);
    P1Packet packet = {1, 2, 3, 4, 5}, before = packet;
    int received = p1_fw_rx_next(f, bytes, sizeof bytes, &packet, 100);
    uint32_t completed = f->mc->completed;
    int stopped = p1_fw_rx_stop(f);
    uint32_t after = p1_fw_generation(f);
    char last_error[384]; snprintf(last_error,sizeof last_error,"%s",p1_fw_error(f));
    p1_fw_close(f);
    if (received != 0 || stopped != 0 || generation != after || completed != 0) {
        fprintf(stderr,"SCBF empty queue failed: received=%d stopped=%d generation=%u->%u bytes=%u error=%s\n",
                received,stopped,generation,after,completed,last_error);
        return 1;
    }
    if (memcmp(&packet, &before, sizeof packet) != 0) {
        fputs("Unexpected synthetic packet\n",stderr);return 1;
    }
    for (size_t i=0;i<sizeof bytes;++i) if (bytes[i] != 0x37) {
        fputs("Unexpected payload returned to smoke caller\n",stderr);return 1;
    }
    printf("PASS: local SCBF/single-channel payload-only; IRM channel=%u; 100ms empty; generation=%u unchanged; STOP/final flush/close; no camera I/O or fabricated packet\n",
           channel, generation);
    return 0;
}
