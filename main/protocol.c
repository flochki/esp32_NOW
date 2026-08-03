#include "protocol.h"

#include <string.h>

size_t protocol_encode_cmd(const protocol_frame_t *frame, uint8_t *out, size_t out_len)
{
    if (!frame || !out || out_len < sizeof(protocol_frame_t)) {
        return 0;
    }

    memcpy(out, frame, sizeof(protocol_frame_t));
    return sizeof(protocol_frame_t);
}

bool protocol_decode_cmd(const uint8_t *data, size_t data_len, protocol_frame_t *out)
{
    if (!data || !out || data_len < sizeof(protocol_frame_t)) {
        return false;
    }

    memcpy(out, data, sizeof(protocol_frame_t));

    if (out->magic != PROTOCOL_MAGIC || out->version != PROTOCOL_VERSION) {
        return false;
    }

    return true;
}

protocol_frame_t protocol_make_ack(uint8_t source_node, uint8_t target_node, uint16_t command_id, uint16_t relay_mask)
{
    protocol_frame_t ack = {
        .magic = PROTOCOL_MAGIC,
        .version = PROTOCOL_VERSION,
        .cmd_type = CMD_ACK,
        .source_node = source_node,
        .target_node = target_node,
        .relay_index = 0xFF,
        .command_id = command_id,
        .relay_mask = relay_mask,
        .relay_value = 0,
        .reserved = 0,
        .timestamp_ms = 0,
    };

    return ack;
}

size_t protocol_encode_config_cmd(const protocol_config_frame_t *frame, uint8_t *out, size_t out_len)
{
    if (!frame || !out || out_len < sizeof(protocol_config_frame_t)) {
        return 0;
    }

    memcpy(out, frame, sizeof(protocol_config_frame_t));
    return sizeof(protocol_config_frame_t);
}

bool protocol_decode_config_cmd(const uint8_t *data, size_t data_len, protocol_config_frame_t *out)
{
    if (!data || !out || data_len < sizeof(protocol_config_frame_t)) {
        return false;
    }

    memcpy(out, data, sizeof(protocol_config_frame_t));

    if (out->magic != PROTOCOL_MAGIC || out->version != PROTOCOL_VERSION) {
        return false;
    }

    return true;
}
