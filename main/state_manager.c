#include "state_manager.h"

#include <stdbool.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "app_config.h"
#include "espnow_link.h"
#include "relay_driver.h"
#include "touch_driver.h"

static const char *TAG = "state_manager";

typedef struct {
    uint16_t relay_mask;
    uint32_t last_seen_ms;
} node_state_t;

static node_state_t s_nodes[APP_MAX_NODES + 1];
static uint8_t s_local_node_id;
static app_node_role_t s_role;
static uint16_t s_next_command_id;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static void apply_local_relay(uint8_t relay_index, bool value)
{
    if (relay_set(relay_index, value) == ESP_OK) {
        s_nodes[s_local_node_id].relay_mask = relay_get_all();
        s_nodes[s_local_node_id].last_seen_ms = now_ms();
    }
}

esp_err_t state_manager_init(const state_manager_init_t *init_cfg)
{
    if (!init_cfg || init_cfg->node_id == 0 || init_cfg->node_id > APP_MAX_NODES) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(s_nodes, 0, sizeof(s_nodes));

    s_local_node_id = init_cfg->node_id;
    s_role = init_cfg->role;
    s_next_command_id = 1;

    s_nodes[s_local_node_id].relay_mask = relay_get_all();
    s_nodes[s_local_node_id].last_seen_ms = now_ms();

    ESP_LOGI(TAG, "state manager init node=%u role=%u", s_local_node_id, (unsigned)s_role);
    return ESP_OK;
}

void state_manager_process_touch(void)
{
    touch_scan_result_t result;
    if (touch_scan(&result) != ESP_OK || !result.changed) {
        return;
    }

    for (uint8_t i = 0; i < APP_MAX_TOUCH_PADS; ++i) {
        if (result.rising_mask & (1U << i)) {
            bool current = (relay_get_all() & (1U << i)) != 0;
            ESP_LOGI(TAG, "Touch press: node=%u button=%u relay_before=%u",
                     s_local_node_id, (unsigned)i, current ? 1U : 0U);
            apply_local_relay(i, !current);

            protocol_frame_t frame = {
                .magic = PROTOCOL_MAGIC,
                .version = PROTOCOL_VERSION,
                .cmd_type = CMD_STATE_SYNC,
                .source_node = s_local_node_id,
                .target_node = 0,
                .relay_index = 0xFF,
                .command_id = s_next_command_id++,
                .relay_mask = relay_get_all(),
                .relay_value = 0,
                .reserved = 0,
                .timestamp_ms = now_ms(),
            };
            espnow_broadcast_cmd(&frame);
        }
    }
}

void state_manager_on_rx_frame(const uint8_t *mac, const protocol_frame_t *frame)
{
    if (!frame || frame->source_node == 0 || frame->source_node > APP_MAX_NODES) {
        return;
    }

    s_nodes[frame->source_node].last_seen_ms = now_ms();

    if (frame->cmd_type == CMD_HEARTBEAT) {
        if (mac) {
            ESP_LOGI(TAG,
                     "Heartbeat received: role=%s from node=%u MAC=%02X:%02X:%02X:%02X:%02X:%02X",
                     (s_role == ROLE_MASTER) ? "master" : "peer",
                     frame->source_node,
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        } else {
            ESP_LOGI(TAG,
                     "Heartbeat received: role=%s from node=%u MAC=UNKNOWN",
                     (s_role == ROLE_MASTER) ? "master" : "peer",
                     frame->source_node);
        }
        return;
    }

    if (frame->cmd_type == CMD_SET_RELAY && frame->target_node == s_local_node_id) {
        if (frame->relay_index < APP_MAX_RELAYS) {
            apply_local_relay(frame->relay_index, frame->relay_value != 0);
        }

        protocol_frame_t ack = protocol_make_ack(s_local_node_id, frame->source_node, frame->command_id, relay_get_all());
        uint8_t peer_mac[6] = {0};
        if (espnow_find_peer_mac(frame->source_node, peer_mac)) {
            espnow_send_cmd(peer_mac, &ack);
        }
        return;
    }

    if (frame->cmd_type == CMD_SET_ALL && frame->target_node == s_local_node_id) {
        relay_set_all(frame->relay_mask);
        s_nodes[s_local_node_id].relay_mask = relay_get_all();

        protocol_frame_t ack = protocol_make_ack(s_local_node_id, frame->source_node, frame->command_id, relay_get_all());
        uint8_t peer_mac[6] = {0};
        if (espnow_find_peer_mac(frame->source_node, peer_mac)) {
            espnow_send_cmd(peer_mac, &ack);
        }
        return;
    }

    if (frame->cmd_type == CMD_STATE_SYNC || frame->cmd_type == CMD_ACK) {
        s_nodes[frame->source_node].relay_mask = frame->relay_mask;
    }
}

uint16_t state_manager_get_local_relays(void)
{
    return relay_get_all();
}

void state_manager_get_node_snapshot(uint8_t node_id, uint16_t *relay_mask, uint32_t *last_seen_ms)
{
    if (node_id == 0 || node_id > APP_MAX_NODES) {
        if (relay_mask) {
            *relay_mask = 0;
        }
        if (last_seen_ms) {
            *last_seen_ms = 0;
        }
        return;
    }

    if (relay_mask) {
        *relay_mask = s_nodes[node_id].relay_mask;
    }
    if (last_seen_ms) {
        *last_seen_ms = s_nodes[node_id].last_seen_ms;
    }
}

esp_err_t state_manager_apply_remote_set(uint8_t node_id, uint8_t relay_index, uint8_t value, uint16_t *command_id)
{
    if (node_id == 0 || node_id > APP_MAX_NODES || relay_index >= APP_MAX_RELAYS || (value != 0 && value != 1)) {
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t cmd_id = s_next_command_id++;

    if (node_id == s_local_node_id) {
        apply_local_relay(relay_index, value == 1);
        if (command_id) {
            *command_id = cmd_id;
        }
        return ESP_OK;
    }

    uint8_t peer_mac[6] = {0};
    if (!espnow_find_peer_mac(node_id, peer_mac)) {
        return ESP_ERR_NOT_FOUND;
    }

    protocol_frame_t cmd = {
        .magic = PROTOCOL_MAGIC,
        .version = PROTOCOL_VERSION,
        .cmd_type = CMD_SET_RELAY,
        .source_node = s_local_node_id,
        .target_node = node_id,
        .relay_index = relay_index,
        .command_id = cmd_id,
        .relay_mask = 0,
        .relay_value = value,
        .reserved = 0,
        .timestamp_ms = now_ms(),
    };

    esp_err_t err = espnow_send_cmd(peer_mac, &cmd);
    if (err == ESP_OK && command_id) {
        *command_id = cmd_id;
    }

    return err;
}
