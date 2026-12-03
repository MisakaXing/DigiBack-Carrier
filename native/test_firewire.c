/* Exercise event framing on the development Mac; this is not a Linux DMA test.
 * Uses unmodified Linux 6.1 UAPI headers plus test-only type/ioctl shims. */
#include "firewire.c"
#include <assert.h>

static void header(void *p, uint32_t value) {
    uint32_t wire = htonl(value); memcpy(p, &wire, 4);
}
int main(void) {
    P1Fw f = {0};
    P1Packet packets[3] = {0};
    f.fd = f.rx_fd = -1; f.valid = 1; f.generation = 7;
    f.stride = 2048; f.slots = 3; f.channel = 5; f.packets = packets;
    union { uint64_t align; uint8_t bytes[128]; } event = {0};
    struct fw_cdev_event_iso_interrupt *e = (void *)event.bytes;
    e->closure = RX_COOKIE; e->type = FW_CDEV_EVENT_ISO_INTERRUPT;
    e->header_length = 16;
    header(e->header, (2048U << 16) | (5 << 8) | (TCODE_STREAM_DATA << 4));
    header((uint8_t *)e->header + 4, 0x1234);
    header((uint8_t *)e->header + 8, (1152U << 16) | (5 << 8) | (TCODE_STREAM_DATA << 4));
    header((uint8_t *)e->header + 12, 0x2345);
    size_t n = offsetof(struct fw_cdev_event_iso_interrupt, header) + 16;
    assert(receive_event(&f, event.bytes, n) == 0);
    assert(f.completed == 2 && packets[1].length == 1152);
    assert(packets[1].slot == 1 && packets[1].generation == 7 && packets[1].timestamp == 0x2345);
    assert(receive_event(&f, event.bytes, n - 1) == -1); /* truncated event */
    f.completed = 0; e->header_length = 7;
    assert(receive_event(&f, event.bytes, n) == -1); /* incomplete header */
    e->header_length = 8;
    header(e->header, (2049U << 16) | (5 << 8) | (TCODE_STREAM_DATA << 4));
    assert(receive_event(&f, event.bytes, n) == -1); /* overrun */
    header(e->header, (2048U << 16) | (6 << 8) | (TCODE_STREAM_DATA << 4));
    assert(receive_event(&f, event.bytes, n) == -1); /* other channel */
    header(e->header, (2048U << 16) | (5 << 8) | (TCODE_STREAM_DATA << 4));
    f.completed = 3;
    assert(receive_event(&f, event.bytes, n) == -1); /* extra completion */
    struct fw_cdev_event_bus_reset reset = { .type = FW_CDEV_EVENT_BUS_RESET, .generation = 8 };
    assert(receive_event(&f, &reset, sizeof reset) == -1 && !f.valid);
    f.valid = 1; f.resource_handle = 19;
    struct fw_cdev_event_iso_resource resource = {.closure = RESOURCE_COOKIE,
        .type = FW_CDEV_EVENT_ISO_RESOURCE_ALLOCATED, .handle = 19, .channel = 5,
        .bandwidth = BANDWIDTH_EXCLUSIVE};
    assert(receive_event(&f, &resource, sizeof resource) == 0 && f.resource_ready);
    resource.bandwidth = 0;
    assert(receive_event(&f, &resource, sizeof resource) == -1);
    resource.type = FW_CDEV_EVENT_ISO_RESOURCE_DEALLOCATED;
    assert(receive_event(&f, &resource, sizeof resource) == -1);
    f.valid=1;f.completed=0;f.stride=4096;f.slots=3;
    e->header_length=16;
    header(e->header,(4096U<<16)|(5<<8)|(TCODE_STREAM_DATA<<4));
    header((uint8_t*)e->header+8,(2692U<<16)|(5<<8)|(TCODE_STREAM_DATA<<4));
    assert(receive_event(&f,event.bytes,n)==0&&f.completed==2&&packets[1].length==2692);
    uint8_t data[4096];
    memset(data, 0xa5, sizeof data);
    assert(marker_offset(data, sizeof data) == sizeof data);
    for (size_t offset = 2064; offset < sizeof data; offset += sizeof rx_marker)
        memcpy(data + offset, &rx_marker, sizeof rx_marker);
    assert(marker_offset(data, sizeof data) == 2064);
    assert(marker_offset(data, 2064 + RX_FILL_RUN - 1) == 2064 + RX_FILL_RUN - 1);
    assert(marker_offset(data, 2064 + RX_FILL_RUN) == 2064);
    puts("PASS: native event framing, short packet, channel/length/queue checks, reset, IRM loss");
    return 0;
}
