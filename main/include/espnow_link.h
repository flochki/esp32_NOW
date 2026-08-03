#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "protocol.h"

typedef void (*espnow_rx_handler_t)(const uint8_t *mac_addr, const protocol_frame_t *frame);
typedef void (*espnow_config_rx_handler_t)(const uint8_t *mac_addr, const protocol_config_frame_t *frame);

typedef struct {
    uint8_t mac[6];
    uint8_t node_id;
} peer_entry_t;

esp_err_t espnow_link_init(uint8_t local_node_id, espnow_rx_handler_t on_rx);
void espnow_link_set_config_handler(espnow_config_rx_handler_t handler);
esp_err_t espnow_add_peer(const uint8_t mac[6], uint8_t node_id);
esp_err_t espnow_send_cmd(const uint8_t mac[6], const protocol_frame_t *frame);
esp_err_t espnow_send_config_cmd(const uint8_t mac[6], const protocol_config_frame_t *frame);
esp_err_t espnow_broadcast_cmd(const protocol_frame_t *frame);
bool espnow_find_peer_mac(uint8_t node_id, uint8_t out_mac[6]);
uint8_t espnow_get_local_node_id(void);
void espnow_retry_unacked(void);
