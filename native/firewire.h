#ifndef PHASEONE_FIREWIRE_H
#define PHASEONE_FIREWIRE_H
#include <stdint.h>
#include <stddef.h>
typedef struct P1Fw P1Fw;
typedef struct { uint32_t length, header, timestamp, generation, slot; } P1Packet;
P1Fw *p1_fw_open(const char *path, char *error, size_t capacity);
void p1_fw_close(P1Fw *fw);
int p1_fw_rom(P1Fw *fw, uint32_t *words, size_t capacity, size_t *actual);
int p1_fw_read(P1Fw *fw, uint64_t address, uint32_t *value);
int p1_fw_write(P1Fw *fw, uint64_t address, uint32_t value);
typedef struct { uint64_t offset; uint32_t length, generation, source_node_id, destination_node_id, card; } P1AsyncPacket;
int p1_fw_write_block(P1Fw *fw, uint64_t address, const uint8_t *data, uint32_t length);
int p1_fw_async_start(P1Fw *fw, uint64_t address, uint32_t length, uint64_t *allocated, uint32_t *local_node_id);
int p1_fw_async_next(P1Fw *fw, uint8_t *data, size_t capacity, P1AsyncPacket *packet, uint32_t timeout_ms);
int p1_fw_async_stop(P1Fw *fw);
uint32_t p1_fw_generation(P1Fw *fw);
int p1_fw_get_generation(P1Fw *fw, uint32_t *generation);
int p1_fw_path_speed(P1Fw *fw);
int p1_fw_rx_start(P1Fw *fw, uint32_t packet_bytes, uint32_t packets,
                   uint32_t speed, uint32_t *channel);
int p1_fw_rx_next(P1Fw *fw, uint8_t *payload, size_t capacity,
                  P1Packet *packet, uint32_t timeout_ms);
int p1_fw_rx_stop(P1Fw *fw);
int p1_fw_rx_flush(P1Fw *fw);
int p1_fw_rx_quiesce(P1Fw *fw);
const char *p1_fw_error(P1Fw *fw);
#endif
