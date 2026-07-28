#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROTOCOL_MAGIC 0xA7
#define PROTOCOL_VERSION 1

typedef enum {
    CMD_SET_RELAY = 1,
    CMD_SET_ALL = 2,
    CMD_STATE_SYNC = 3,
    CMD_TOUCH_EVENT = 4,
    CMD_ACK = 5,
    CMD_HEARTBEAT = 6,
} protocol_cmd_type_t;

typedef struct {
    uint8_t magic;
    uint8_t version;
    uint8_t cmd_type;
    uint8_t source_node;
    uint8_t target_node;
    uint8_t relay_index;
    uint16_t command_id;
    uint16_t relay_mask;
    uint8_t relay_value;
    uint8_t reserved;
    uint32_t timestamp_ms;
} protocol_frame_t;

size_t protocol_encode_cmd(const protocol_frame_t *frame, uint8_t *out, size_t out_len);
bool protocol_decode_cmd(const uint8_t *data, size_t data_len, protocol_frame_t *out);
protocol_frame_t protocol_make_ack(uint8_t source_node, uint8_t target_node, uint16_t command_id, uint16_t relay_mask);
