/* Linux cdev ABI bridge. Camera policy and file handling live in Rust.
 * Compile against the target's installed linux/firewire-cdev.h, never a
 * hand-copied ioctl layout. Separate fds isolate CSR responses from DMA events.
 */
#define _POSIX_C_SOURCE 200809L
#include "firewire.h"
#include <linux/firewire-cdev.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define EVENT_CAPACITY 65536
#define ROM_WORDS 1024
#define RESOURCE_COOKIE UINT64_C(0x50315245534f5552)
#define RX_COOKIE UINT64_C(0x503152585354524d)
#define BANDWIDTH_EXCLUSIVE 4915U
#define RX_FILL 0xa5
#define RX_FILL_RUN 64U
#define RX_AUDIT_LIMIT 64U
/* A nonuniform whole-cache-line marker cannot be mistaken for a flat or
 * saturated part of the sensor. Check the reported payload, not slot padding. */
static const uint64_t rx_marker = UINT64_C(0x91c4d8835b2ee6ad);

struct RxAuditSample {
    uint32_t slot, offset, length;
};

struct P1Fw {
    int fd, rx_fd, async_fd, valid, running, poll_completions;
    char *path;
    char error[384];
    uint32_t generation, version, rom[ROM_WORDS];
    size_t rom_words;
    uint64_t request_id, async_offset;
    uint32_t node_id, local_node_id, card, async_length;
    uint32_t resource_handle, context_handle, channel;
    uint32_t stride, slots, completed, consumed;
    int64_t next_generation_check_ms;
    int resource_owned, context_created, resource_ready;
    uint8_t *dma;
    size_t dma_bytes;
    P1Packet *packets;
    int audit_cache, audit_clean_before_queue;
    uint32_t audit_count;
    struct RxAuditSample audit_samples[RX_AUDIT_LIMIT];
};

#if defined(__linux__) && defined(__aarch64__)
static void refresh_dma_cache(const uint8_t *data, size_t length) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4U << ((ctr >> 16) & 15);
    uintptr_t end = (uintptr_t)data + length;
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t address = (uintptr_t)data & ~(line - 1); address < end; address += line)
        __asm__ volatile("dc civac, %0" :: "r"(address) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
#endif

static size_t marker_offset(const uint8_t *data, size_t length) {
    const size_t block = sizeof rx_marker;
    unsigned matched = 0;
    for (size_t offset = 0; offset + block <= length; offset += block) {
        uint64_t word;
        memcpy(&word, data + offset, block);
        matched = word == rx_marker ? matched + 1 : 0;
        if (matched == RX_FILL_RUN / block) return offset + block - RX_FILL_RUN;
    }
    return length;
}

#if defined(__linux__) && defined(__aarch64__)
static void audit_received_slot(P1Fw *f, const uint8_t *payload, size_t length) {
    size_t offset = 0;
    while (offset < length) {
        const uint8_t *first = memchr(payload + offset, RX_FILL, length - offset);
        if (!first) return;
        size_t start = (size_t)(first - payload);
        offset = start + 1;
        while (offset < length && payload[offset] == RX_FILL) ++offset;
        if (offset - start < RX_FILL_RUN) continue;
        if (f->audit_count < RX_AUDIT_LIMIT)
            f->audit_samples[f->audit_count++] = (struct RxAuditSample){f->consumed, start, offset - start};
    }
}

static void audit_stopped_slots(P1Fw *f) {
    unsigned recovered = 0;
    for (uint32_t i = 0; i < f->audit_count; ++i) {
        const struct RxAuditSample *sample = &f->audit_samples[i];
        const uint8_t *data = f->dma + (size_t)sample->slot * f->stride + sample->offset;
        refresh_dma_cache(data, sample->length);
        unsigned remaining = 0;
        if (f->audit_cache) {
            for (uint32_t j = 0; j < sample->length; ++j) remaining += data[j] == RX_FILL;
        } else {
            const uint8_t *marker = (const uint8_t *)&rx_marker;
            for (uint32_t j = 0; j < sample->length; ++j)
                remaining += data[j] == marker[(sample->offset + j) % sizeof rx_marker];
        }
        recovered += sample->length - remaining;
        fprintf(stderr, "rx-dma-audit slot=%u offset=%u run=%u marker_bytes_after_stop_sync=%u\n",
                sample->slot, sample->offset, sample->length, remaining);
    }
    fprintf(stderr, "rx-dma-audit completed=%u consumed=%u clean_before_queue=%d suspects=%u changed_bytes=%u\n",
            f->completed, f->consumed, f->audit_clean_before_queue, f->audit_count, recovered);
}
#endif

static int fail(P1Fw *f, const char *format, ...) {
    va_list args; va_start(args, format);
    vsnprintf(f->error, sizeof(f->error), format, args);
    va_end(args); return -1;
}
static int system_fail(P1Fw *f, const char *operation) {
    int saved = errno;
    return fail(f, "%s: %s (errno %d)", operation, strerror(saved), saved);
}
static int64_t monotonic_ms(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) return -1;
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static uint32_t load_be32(const void *p) {
    uint32_t value; memcpy(&value, p, sizeof value); return ntohl(value);
}
static int read_event(P1Fw *f, int fd, void *buffer, size_t capacity, int timeout) {
    struct pollfd p = { .fd = fd, .events = POLLIN };
    int result = poll(&p, 1, timeout);
    /* EINTR propagates to Rust, allowing its signal flag and cleanup to run. */
    if (result < 0) return system_fail(f, "poll FireWire event");
    if (result == 0) return 0;
    if (p.revents & (POLLERR | POLLHUP | POLLNVAL))
        return fail(f, "FireWire device disconnected or event fd failed");
    ssize_t length = read(fd, buffer, capacity);
    if (length < 0) return system_fail(f, "read FireWire event");
    if ((size_t)length < offsetof(struct fw_cdev_event_common, type) + sizeof(uint32_t))
        return fail(f, "Truncated FireWire event (%zd bytes)", length);
    return (int)length;
}

static int check_reset(P1Fw *f, const void *data, size_t length) {
    if (length < sizeof(struct fw_cdev_event_bus_reset))
        return fail(f, "Truncated bus reset event");
    const struct fw_cdev_event_bus_reset *e = data;
    if (e->generation != f->generation) {
        f->valid = 0;
        return fail(f, "Bus reset: generation %u -> %u; completed=%u consumed=%u; discard partial image and rediscover GUID",
                    f->generation, e->generation, f->completed, f->consumed);
    }
    return 0;
}

static int get_info(P1Fw *f, int fd, int initial) {
    struct fw_cdev_event_bus_reset reset = {0};
    struct fw_cdev_get_info info = {
        .version = 5, .rom_length = sizeof(f->rom),
        .rom = (uintptr_t)f->rom,
        .bus_reset = (uintptr_t)&reset,
        .bus_reset_closure = 1
    };
    if (ioctl(fd, FW_CDEV_IOC_GET_INFO, &info) < 0)
        return system_fail(f, "FW_CDEV_IOC_GET_INFO");
    if (info.version < 5)
        return fail(f, "FireWire cdev API %u is too old; API >=5 required for preserved receive headers", info.version);
    if (info.rom_length > sizeof(f->rom) || info.rom_length % 4 || info.rom_length < 20)
        return fail(f, "Invalid/oversized ROM length %u", info.rom_length);
    if (!initial && reset.generation != f->generation) {
        f->valid = 0;
        return fail(f, "Bus generation changed while opening receive fd");
    }
    f->rom_words = info.rom_length / 4;
    f->version = info.version;
    f->node_id = reset.node_id; f->local_node_id = reset.local_node_id; f->card = info.card;
    f->generation = reset.generation;
    return 0;
}

P1Fw *p1_fw_open(const char *path, char *error, size_t capacity) {
    P1Fw *f = calloc(1, sizeof *f);
    if (!f) { if (capacity) snprintf(error, capacity, "Out of memory"); return NULL; }
    f->fd = f->rx_fd = f->async_fd = -1;
    f->valid = 1;
    const char *completion_poll = getenv("PHASEONE_ISO_POLL_COMPLETIONS");
    f->poll_completions = completion_poll && strcmp(completion_poll, "1") == 0;
#if defined(__linux__) && defined(__aarch64__)
    const char *audit = getenv("PHASEONE_RX_DMA_AUDIT");
    f->audit_clean_before_queue = audit && strcmp(audit, "clean") == 0;
    f->audit_cache = f->audit_clean_before_queue || (audit && strcmp(audit, "observe") == 0);
#endif
    if (!path || !(f->path = strdup(path))) {
        fail(f, "Invalid path or out of memory"); goto bad;
    }
    f->fd = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (f->fd < 0) { system_fail(f, "open FireWire cdev"); goto bad; }
    if (flock(f->fd, LOCK_EX | LOCK_NB) < 0) {
        system_fail(f, "lock FireWire cdev (another cooperating client may be active)"); goto bad;
    }
    if (get_info(f, f->fd, 1) < 0) goto bad;
    return f;
bad:
    if (capacity) snprintf(error, capacity, "%s", f->error);
    p1_fw_close(f); return NULL;
}

const char *p1_fw_error(P1Fw *f) { return f ? f->error : "No FireWire device"; }
static int check_local_generation(P1Fw *f) {
    struct fw_cdev_event_bus_reset reset = {0};
    /* GET_INFO reads the kernel's cached topology. rom=0 deliberately avoids
     * even copying ROM data; this sends no CSR/PHY request to the back.
     * A remote node's reset EVENT may be delayed while its ROM refresh fails,
     * although fw_node_event has already updated device->generation. */
    struct fw_cdev_get_info info = {
        .version = 5, .bus_reset = (uintptr_t)&reset, .bus_reset_closure = 1
    };
    if (ioctl(f->fd, FW_CDEV_IOC_GET_INFO, &info) < 0) {
        f->valid = 0; /* Cannot establish that a restore still targets this node. */
        return system_fail(f, "FW_CDEV_IOC_GET_INFO local generation");
    }
    if (info.version < 5) {
        f->valid = 0;
        return fail(f, "FireWire generation query returned an unsupported API version");
    }
    return check_reset(f, &reset, sizeof reset);
}
int p1_fw_get_generation(P1Fw *f, uint32_t *generation) {
    if (f->valid && f->fd >= 0) {
        int64_t now = monotonic_ms();
        if (now < 0) {
            f->valid = 0;
            system_fail(f, "monotonic clock for generation check");
        } else if (!f->running || now >= f->next_generation_check_ms) {
            f->next_generation_check_ms = now + 100;
            check_local_generation(f);
        }
    }
    *generation = f->generation;
    /* Preserve the actual error: a clock/GET_INFO failure is not a bus reset.
     * Invalid contexts still reject every write and checked generation call. */
    return f->valid ? 0 : -1;
}
uint32_t p1_fw_generation(P1Fw *f) {
    return f->generation; /* diagnostic snapshot, never a fabricated generation */
}
int p1_fw_rom(P1Fw *f, uint32_t *words, size_t capacity, size_t *actual) {
    if (!f->valid) return fail(f, "Bus generation is invalid; reopen by GUID");
    *actual = f->rom_words;
    if (capacity < f->rom_words) return fail(f, "ROM destination buffer too small");
    memcpy(words, f->rom, f->rom_words * sizeof(uint32_t));
    return 0;
}

static int transaction(P1Fw *f, uint64_t address, uint32_t *value, int writing) {
    if (!f->valid) return fail(f, "Bus generation is invalid; do not restore registers on a new generation");
    if (address >> 48 || address % 4) return fail(f, "CSR address must be aligned and fit 48 bits");
    uint32_t wire = htonl(*value);
    struct fw_cdev_send_request request = {
        .tcode = writing ? TCODE_WRITE_QUADLET_REQUEST : TCODE_READ_QUADLET_REQUEST,
        .length = 4, .offset = address, .closure = ++f->request_id,
        .data = writing ? (uintptr_t)&wire : 0,
        .generation = f->generation
    };
    if (ioctl(f->fd, FW_CDEV_IOC_SEND_REQUEST, &request) < 0)
        return system_fail(f, "FW_CDEV_IOC_SEND_REQUEST");
    int64_t deadline = monotonic_ms() + 3000;
    union { uint64_t align; uint8_t bytes[EVENT_CAPACITY]; } event;
    while (1) {
        int64_t remaining = deadline - monotonic_ms();
        if (remaining <= 0) return fail(f, "CSR response timeout at 0x%012llx", (unsigned long long)address);
        int n = read_event(f, f->fd, event.bytes, sizeof(event.bytes), (int)remaining);
        if (n < 0) return -1;
        if (!n) continue;
        const struct fw_cdev_event_common *common = (const void *)event.bytes;
        if (common->type == FW_CDEV_EVENT_BUS_RESET) {
            if (check_reset(f, event.bytes, (size_t)n) < 0) return -1;
            continue;
        }
        if (common->type != FW_CDEV_EVENT_RESPONSE)
            return fail(f, "Unexpected event type %u on CSR fd", common->type);
        const struct fw_cdev_event_response *response = (const void *)event.bytes;
        size_t at = offsetof(struct fw_cdev_event_response, data);
        if ((size_t)n < at || response->length > (size_t)n - at)
            return fail(f, "Truncated CSR response");
        /* Timed-out transactions can complete later; never associate by arrival order. */
        if (response->closure != request.closure) continue;
        if (response->rcode != RCODE_COMPLETE) {
            /* A generation rejection is definitive even if the separate
             * reset event is still waiting for a successful kernel ROM scan. */
            if (response->rcode == RCODE_GENERATION) f->valid = 0;
            return fail(f, "CSR response rcode=0x%x at 0x%012llx", response->rcode, (unsigned long long)address);
        }
        if ((!writing && response->length != 4) || (writing && response->length != 0))
            return fail(f, "Unexpected CSR response length %u", response->length);
        if (!writing) *value = load_be32(response->data);
        return 0;
    }
}
int p1_fw_read(P1Fw *f, uint64_t address, uint32_t *value) {
    *value = 0; return transaction(f, address, value, 0);
}
int p1_fw_write(P1Fw *f, uint64_t address, uint32_t value) {
    return transaction(f, address, &value, 1);
}

static int receive_event(P1Fw *f, const void *data, size_t length) {
    const struct fw_cdev_event_common *common = data;
    switch (common->type) {
    case FW_CDEV_EVENT_BUS_RESET: return check_reset(f, data, length);
    case FW_CDEV_EVENT_ISO_RESOURCE_ALLOCATED: {
        if (length < sizeof(struct fw_cdev_event_iso_resource))
            return fail(f, "Truncated IRM allocation event");
        const struct fw_cdev_event_iso_resource *r = data;
        if (r->closure != RESOURCE_COOKIE || r->handle != f->resource_handle)
            return fail(f, "IRM allocation handle/closure mismatch");
        if (r->channel < 0 || r->channel > 63 || r->bandwidth != BANDWIDTH_EXCLUSIVE)
            return fail(f, "IRM allocation failed: channel %d, bandwidth %d", r->channel, r->bandwidth);
        f->channel = (uint32_t)r->channel; f->resource_ready = 1;
        return 0;
    }
    case FW_CDEV_EVENT_ISO_RESOURCE_DEALLOCATED:
        return fail(f, "IRM resources lost; discard this image");
    case FW_CDEV_EVENT_ISO_INTERRUPT: {
        const struct fw_cdev_event_iso_interrupt *e = data;
        size_t at = offsetof(struct fw_cdev_event_iso_interrupt, header);
        if (length < at || e->header_length > length - at || e->header_length % 8)
            return fail(f, "Truncated/misaligned ISO interrupt headers");
        if (e->closure != RX_COOKIE) return fail(f, "ISO context closure mismatch");
        uint32_t count = e->header_length / 8;
        if (count > f->slots - f->completed) return fail(f, "More completed packets than queued DMA slots");
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *p = (const uint8_t *)e->header + i * 8;
            uint32_t h = load_be32(p), bytes = h >> 16;
            if (bytes > f->stride) return fail(f, "ISO packet length %u exceeds slot capacity %u", bytes, f->stride);
            if (((h >> 8) & 63) != f->channel || ((h >> 4) & 15) != TCODE_STREAM_DATA)
                return fail(f, "ISO packet channel/tcode mismatch: 0x%08x", h);
            uint32_t slot = f->completed++;
            f->packets[slot] = (P1Packet){bytes, h, load_be32(p + 4), f->generation, slot};
        }
        return 0;
    }
    default: return fail(f, "Unexpected event type %u on ISO fd", common->type);
    }
}

static int queue_receive_descriptors(P1Fw *f, struct fw_cdev_queue_iso *queue) {
    /* The ARM atomic DMA pool can grow asynchronously. A zero-count queue
     * result leaves the remaining descriptor list intact, so retry it before
     * enabling either the host context or the camera's image transmitter. */
    int64_t deadline = monotonic_ms() + 2000;
    while (queue->size) {
        uint32_t previous = queue->size;
        int queued = ioctl(f->rx_fd, FW_CDEV_IOC_QUEUE_ISO, queue);
        if (queued < 0) return system_fail(f, "FW_CDEV_IOC_QUEUE_ISO");
        if (queue->size > previous || queue->size % sizeof(uint32_t))
            return fail(f, "Invalid ISO queue remainder: before=%u after=%u returned=%d",
                        previous, queue->size, queued);
        if (queue->size == previous) {
            if (monotonic_ms() >= deadline)
                return fail(f, "ISO DMA queue stalled: remaining=%u returned=%d; inspect kernel DMA pool",
                            queue->size, queued);
            const struct timespec pause = {.tv_nsec = 10000000};
            if (nanosleep(&pause, NULL) < 0) return system_fail(f, "ISO queue retry wait");
        }
    }
    return 0;
}

int p1_fw_rx_start(P1Fw *f, uint32_t stride, uint32_t slots,
                   uint32_t speed, uint32_t *channel) {
    if (!f->valid) return fail(f, "Cannot start receiver after bus reset");
    if (f->rx_fd >= 0) return fail(f, "Receiver already owns resources");
    if (!slots || slots > 100000 || !stride || stride > 65532 || stride % 4 || speed > 2)
        return fail(f, "Invalid receive geometry/speed");
    /* First bring-up reserves the entire isochronous budget on a dedicated bus.
     * It avoids an unverified packet-overhead estimate. Shared-bus optimization
     * is intentionally deferred; no transmission is enabled on allocation failure.
     */
    if (((uint64_t)(stride + 12) << (2 - speed)) + 100 > BANDWIDTH_EXCLUSIVE)
        return fail(f, "Packet exceeds conservative per-cycle bus budget");
    uint64_t bytes = (uint64_t)stride * slots;
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || bytes > 512U * 1024U * 1024U)
        return fail(f, "Invalid page size or excessive DMA buffer");
    f->stride = stride; f->slots = slots;
    f->completed = f->consumed = 0;
    f->audit_count = 0;
    f->dma_bytes = (size_t)((bytes + page - 1) / page * page);
    f->packets = calloc(slots, sizeof(P1Packet));
    if (!f->packets) return fail(f, "Out of memory for packet metadata");
    f->rx_fd = open(f->path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (f->rx_fd < 0) { system_fail(f, "open ISO fd"); goto bad; }
    if (get_info(f, f->rx_fd, 0) < 0) goto bad;
    struct fw_cdev_allocate_iso_resource resource = {
        .closure = RESOURCE_COOKIE, .channels = UINT64_MAX,
        .bandwidth = BANDWIDTH_EXCLUSIVE
    };
    if (ioctl(f->rx_fd, FW_CDEV_IOC_ALLOCATE_ISO_RESOURCE, &resource) < 0) {
        system_fail(f, "FW_CDEV_IOC_ALLOCATE_ISO_RESOURCE"); goto bad;
    }
    f->resource_handle = resource.handle; f->resource_owned = 1;
    int64_t deadline = monotonic_ms() + 5000;
    union { uint64_t align; uint8_t bytes[EVENT_CAPACITY]; } event;
    while (!f->resource_ready) {
        int64_t remaining = deadline - monotonic_ms();
        if (remaining <= 0) { fail(f, "Timed out waiting for IRM allocation event"); goto bad; }
        int n = read_event(f, f->rx_fd, event.bytes, sizeof event.bytes, (int)remaining);
        if (n < 0 || (n && receive_event(f, event.bytes, (size_t)n) < 0)) goto bad;
    }
    struct fw_cdev_create_iso_context context = {
        .type = FW_CDEV_ISO_CONTEXT_RECEIVE, .header_size = 8,
        .channel = f->channel, .closure = RX_COOKIE
    };
    if (ioctl(f->rx_fd, FW_CDEV_IOC_CREATE_ISO_CONTEXT, &context) < 0) {
        system_fail(f, "FW_CDEV_IOC_CREATE_ISO_CONTEXT"); goto bad;
    }
    f->context_handle = context.handle; f->context_created = 1;
    f->dma = mmap(NULL, f->dma_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, f->rx_fd, 0);
    if (f->dma == MAP_FAILED) { f->dma = NULL; system_fail(f, "mmap DMA buffer"); goto bad; }
    if (f->audit_cache) {
        memset(f->dma, RX_FILL, f->dma_bytes);
    } else {
        for (size_t offset = 0; offset < f->dma_bytes; offset += sizeof rx_marker)
            memcpy(f->dma + offset, &rx_marker, sizeof rx_marker);
    }
#if defined(__linux__) && defined(__aarch64__)
    /* The test pattern must reach memory before the controller owns the buffer.
     * During capture the application only reads it, so the post-STOP clean and
     * invalidate cannot write back dirty application data over the transfer. */
    if (f->audit_clean_before_queue || !f->audit_cache)
        refresh_dma_cache(f->dma, f->dma_bytes);
#endif
    uint32_t *descriptors = calloc(slots, sizeof(uint32_t));
    if (!descriptors) { fail(f, "Out of memory for RX descriptors"); goto bad; }
    /* Frames can end before the last allocated slot. Report individual
     * completions near the tail, including for H25's optional 2048-byte packets. */
    for (uint32_t i = 0; i < slots; ++i)
        descriptors[i] = FW_CDEV_ISO_HEADER_LENGTH(8) | FW_CDEV_ISO_PAYLOAD_LENGTH(stride)
                       | (((i + 1) % 128 == 0 || i + 512 >= slots) ? FW_CDEV_ISO_INTERRUPT : 0);
    struct fw_cdev_queue_iso queue = {
        .packets = (uintptr_t)descriptors, .data = (uintptr_t)f->dma,
        .size = slots * sizeof(uint32_t), .handle = context.handle
    };
    if (queue_receive_descriptors(f, &queue) < 0) { free(descriptors); goto bad; }
    free(descriptors);
    struct fw_cdev_start_iso start = { .cycle = -1, .sync = 0,
        .tags = FW_CDEV_ISO_CONTEXT_MATCH_ALL_TAGS, .handle = context.handle };
    if (ioctl(f->rx_fd, FW_CDEV_IOC_START_ISO, &start) < 0) {
        system_fail(f, "FW_CDEV_IOC_START_ISO"); goto bad;
    }
    f->running = 1; *channel = f->channel;
    return 0;
bad: {
    char error[sizeof f->error]; memcpy(error, f->error, sizeof error);
    p1_fw_rx_stop(f); memcpy(f->error, error, sizeof error); return -1;
    }
}

int p1_fw_rx_next(P1Fw *f, uint8_t *payload, size_t capacity,
                  P1Packet *packet, uint32_t timeout_ms) {
    if (!f->valid || !f->running) return fail(f, "Receiver is stopped or bus generation invalid");
    int64_t deadline = monotonic_ms() + timeout_ms;
    union { uint64_t align; uint8_t bytes[EVENT_CAPACITY]; } event;
    /* Drain queued events before exposing completed bytes, so a queued reset
     * invalidates even a previously completed batch. */
    for (;;) {
        int n = read_event(f, f->rx_fd, event.bytes, sizeof event.bytes, 0);
        if (n < 0 || (n && receive_event(f, event.bytes, (size_t)n) < 0)) return -1;
        if (!n) break;
    }
    while (f->consumed == f->completed) {
        if (f->consumed == f->slots) return fail(f, "Receive queue exhausted");
        int64_t remaining = deadline - monotonic_ms();
        if (remaining <= 0) return 0;
        int n = read_event(f, f->rx_fd, event.bytes, sizeof event.bytes, (int)remaining);
        if (n == 0 && f->poll_completions) {
            /* Poll the driver's completed descriptors through the standard
             * cdev API when a controller completion interrupt is delayed.
             * The driver performs its normal DMA synchronization and framing. */
            struct fw_cdev_flush_iso flush = {.handle = f->context_handle};
            if (ioctl(f->rx_fd, FW_CDEV_IOC_FLUSH_ISO, &flush) < 0)
                return system_fail(f, "FW_CDEV_IOC_FLUSH_ISO");
            n = read_event(f, f->rx_fd, event.bytes, sizeof event.bytes, 0);
        }
        if (n < 0 || (n && receive_event(f, event.bytes, (size_t)n) < 0)) return -1;
    }
    *packet = f->packets[f->consumed];
    if (packet->length > capacity) return fail(f, "Packet destination buffer too small");
    const uint8_t *slot = f->dma + (size_t)f->consumed * f->stride;
    memcpy(payload, slot, packet->length);
    if (!f->audit_cache) {
        size_t marker = marker_offset(payload, packet->length);
#if defined(__linux__) && defined(__aarch64__)
        if (marker < packet->length) {
            /* The application never dirties a slot after handing it to DMA. */
            refresh_dma_cache(slot, packet->length);
            memcpy(payload, slot, packet->length);
            size_t refreshed = marker_offset(payload, packet->length);
            fprintf(stderr, "rx-dma-integrity slot=%u length=%u first_marker=%zu marker_after_sync=%zu\n",
                    f->consumed, packet->length, marker, refreshed);
            marker = refreshed;
            if (marker < packet->length && f->audit_count < RX_AUDIT_LIMIT) {
                size_t end = marker + RX_FILL_RUN;
                const uint8_t *expected = (const uint8_t *)&rx_marker;
                while (end < packet->length && payload[end] == expected[end % sizeof rx_marker]) ++end;
                f->audit_samples[f->audit_count++] = (struct RxAuditSample){f->consumed, marker, end - marker};
            }
        }
#endif
        if (marker < packet->length)
            return fail(f, "Incomplete ISO DMA payload at slot %u offset %zu length %u; frame discarded",
                        f->consumed, marker, packet->length);
    }
#if defined(__linux__) && defined(__aarch64__)
    if (f->audit_cache) audit_received_slot(f, payload, packet->length);
#endif
    ++f->consumed;
    return 1;
}

int p1_fw_path_speed(P1Fw *f) {
    if (!f->valid) return fail(f, "Cannot read link speed after bus reset");
    int speed = ioctl(f->fd, FW_CDEV_IOC_GET_SPEED);
    return speed < 0 ? system_fail(f, "FW_CDEV_IOC_GET_SPEED") : speed;
}

int p1_fw_rx_flush(P1Fw *f) {
    if (!f->valid || !f->running) return fail(f, "Cannot flush inactive receiver");
    struct fw_cdev_flush_iso flush = {.handle = f->context_handle};
    return ioctl(f->rx_fd, FW_CDEV_IOC_FLUSH_ISO, &flush) < 0
        ? system_fail(f, "FW_CDEV_IOC_FLUSH_ISO") : 0;
}

int p1_fw_rx_quiesce(P1Fw *f) {
    if (f->rx_fd < 0 || !f->context_created || !f->running) return 0;
    struct fw_cdev_stop_iso stop = {.handle = f->context_handle};
    if (ioctl(f->rx_fd, FW_CDEV_IOC_STOP_ISO, &stop) < 0)
        return system_fail(f, "FW_CDEV_IOC_STOP_ISO");
#if defined(__linux__) && defined(__aarch64__)
    if (f->audit_cache || f->audit_count) audit_stopped_slots(f);
#endif
    f->running = 0;
    return 0;
}

int p1_fw_rx_stop(P1Fw *f) {
    int result = p1_fw_rx_quiesce(f);
    /* Caller first stops the camera. Closing the ISO fd destroys the context
     * and synchronizes its callbacks; mmap remains alive until after close. */
    if (f->rx_fd >= 0) {
        /* Resource/context ownership is fd-scoped. Close also releases a
         * pending automatic reallocation, avoiding duplicate reservations. */
        if (close(f->rx_fd) < 0 && !result) result = system_fail(f, "close ISO fd");
        f->rx_fd = -1;
    }
    if (f->dma) {
        if (munmap(f->dma, f->dma_bytes) < 0 && !result)
            result = system_fail(f, "unmap DMA buffer");
        f->dma = NULL;
    }
    free(f->packets); f->packets = NULL;
    f->resource_ready = f->resource_owned = f->context_created = f->running = 0;
    f->completed = f->consumed = f->slots = 0;
    return result;
}
void p1_fw_close(P1Fw *f) {
    if (!f) return;
    p1_fw_rx_stop(f);
    p1_fw_async_stop(f);
    if (f->fd >= 0) close(f->fd);
    free(f->path); free(f);
}


/* Async calibration replies use their own fd: CSR response polling must never
 * consume incoming writes before userspace can acknowledge them. */
int p1_fw_async_stop(P1Fw *f) {
    int rc = 0;
    if (f->async_fd >= 0 && close(f->async_fd) < 0)
        rc = system_fail(f, "close asynchronous address fd");
    f->async_fd = -1; f->async_length = 0; return rc;
}
int p1_fw_async_start(P1Fw *f, uint64_t address, uint32_t length,
                      uint64_t *allocated, uint32_t *local_node_id) {
    if (!f->valid || f->async_fd >= 0) return fail(f, "Async receiver already open or generation invalid");
    if (!length || length > 0xfffc || address % 4 || length % 4 ||
        address >= (UINT64_C(1)<<48) || length > (UINT64_C(1)<<48)-address)
        return fail(f, "Invalid asynchronous local address range");
    f->async_fd = open(f->path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (f->async_fd < 0) return system_fail(f, "open asynchronous address fd");
    if (get_info(f, f->async_fd, 0) < 0) goto bad;
    struct fw_cdev_allocate a = { .offset=address, .length=length,
        .region_end=address+length, .closure=UINT64_C(0x50314153594e4352) };
    if (ioctl(f->async_fd, FW_CDEV_IOC_ALLOCATE, &a) < 0) {
        system_fail(f, "FW_CDEV_IOC_ALLOCATE"); goto bad;
    }
    f->async_offset=a.offset; f->async_length=length;
    *allocated=a.offset; *local_node_id=f->local_node_id; return 0;
bad: {
    char saved[sizeof f->error]; memcpy(saved,f->error,sizeof saved);
    p1_fw_async_stop(f); memcpy(f->error,saved,sizeof saved); return -1;
    }
}
static int async_request(P1Fw *f, const void *event, size_t n,
                         uint8_t *data, size_t capacity, P1AsyncPacket *packet) {
    const struct fw_cdev_event_request2 *e = event;
    const size_t at=offsetof(struct fw_cdev_event_request2,data);
    if (n < at) return fail(f, "Truncated asynchronous request header");
    uint32_t rcode=RCODE_COMPLETE;
    if (e->closure != UINT64_C(0x50314153594e4352) || e->generation != f->generation ||
        e->card != f->card || e->source_node_id != f->node_id ||
        e->destination_node_id != f->local_node_id)
        rcode=RCODE_ADDRESS_ERROR;
    else if (e->tcode != TCODE_WRITE_BLOCK_REQUEST && e->tcode != TCODE_WRITE_QUADLET_REQUEST)
        rcode=RCODE_TYPE_ERROR;
    else if (!e->length || e->length > n-at || e->length > capacity ||
             e->offset < f->async_offset || e->length > f->async_length ||
             e->offset-f->async_offset > f->async_length-e->length)
        rcode=RCODE_ADDRESS_ERROR;
    struct fw_cdev_send_response reply={.rcode=rcode,.handle=e->handle};
    /* Every well-framed incoming request gets a response, including rejected
     * requests, so the kernel pending request is not leaked. */
    if (ioctl(f->async_fd,FW_CDEV_IOC_SEND_RESPONSE,&reply)<0)
        return system_fail(f,"FW_CDEV_IOC_SEND_RESPONSE");
    if (rcode != RCODE_COMPLETE) return fail(f,"Rejected async write rcode=%u",rcode);
    memcpy(data,e->data,e->length);
    *packet=(P1AsyncPacket){.offset=e->offset,.length=e->length,.generation=e->generation,
        .source_node_id=e->source_node_id,.destination_node_id=e->destination_node_id,.card=e->card};
    return 1;
}
int p1_fw_async_next(P1Fw *f, uint8_t *data, size_t capacity,
                     P1AsyncPacket *packet, uint32_t timeout_ms) {
    if (!f->valid || f->async_fd<0) return fail(f,"Async receiver is closed or generation invalid");
    int64_t deadline=monotonic_ms()+timeout_ms;
    union { uint64_t align; uint8_t bytes[EVENT_CAPACITY]; } event;
    for (;;) {
        int64_t remaining=deadline-monotonic_ms(); if (remaining<=0) return 0;
        int n=read_event(f,f->async_fd,event.bytes,sizeof event.bytes,(int)remaining);
        if (n<0) return -1;
        if (!n) continue;
        const struct fw_cdev_event_common *c=(void *)event.bytes;
        if (c->type==FW_CDEV_EVENT_BUS_RESET) {
            if (check_reset(f,event.bytes,(size_t)n)<0) return -1;
        } else if (c->type==FW_CDEV_EVENT_REQUEST2)
            return async_request(f,event.bytes,(size_t)n,data,capacity,packet);
        else return fail(f,"Unexpected event %u on asynchronous fd",c->type);
    }
}
int p1_fw_write_block(P1Fw *f, uint64_t address, const uint8_t *data, uint32_t length) {
    if (!f->valid || address>>48 || address%4 || !length || length%4 || length>4096 ||
        length > (UINT64_C(1)<<48)-address)
        return fail(f,"Invalid block write address/length or generation");
    struct fw_cdev_send_request q={.tcode=TCODE_WRITE_BLOCK_REQUEST,.length=length,
        .offset=address,.closure=++f->request_id,.data=(uintptr_t)data,.generation=f->generation};
    if (ioctl(f->fd,FW_CDEV_IOC_SEND_REQUEST,&q)<0) return system_fail(f,"SEND_REQUEST block write");
    int64_t deadline=monotonic_ms()+3000;
    union {uint64_t align;uint8_t bytes[EVENT_CAPACITY];} event;
    for (;;) {
        int64_t remaining=deadline-monotonic_ms(); if(remaining<=0)return fail(f,"Block write timeout");
        int n=read_event(f,f->fd,event.bytes,sizeof event.bytes,(int)remaining);
        if(n<0)return -1;
        if(!n)continue;
        const struct fw_cdev_event_common *c=(void *)event.bytes;
        if(c->type==FW_CDEV_EVENT_BUS_RESET){if(check_reset(f,event.bytes,n)<0)return -1;continue;}
        if(c->type!=FW_CDEV_EVENT_RESPONSE)return fail(f,"Unexpected block response event %u",c->type);
        const struct fw_cdev_event_response *r=(void *)event.bytes;
        size_t at=offsetof(struct fw_cdev_event_response,data);
        if((size_t)n<at || r->length>(size_t)n-at)return fail(f,"Truncated block write response");
        if(r->closure!=q.closure)continue;
        if(r->rcode!=RCODE_COMPLETE || r->length)return fail(f,"Block write response rcode=%u length=%u",r->rcode,r->length);
        return 0;
    }
}
