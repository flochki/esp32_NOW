#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "app_config.h"
#include "protocol.h"

typedef struct {
    uint8_t node_id;
    app_node_role_t role;
} state_manager_init_t;

esp_err_t state_manager_init(const state_manager_init_t *init_cfg);
void state_manager_process_touch(void);
void state_manager_on_rx_frame(const uint8_t *mac, const protocol_frame_t *frame);
uint16_t state_manager_get_local_relays(void);
void state_manager_get_node_snapshot(uint8_t node_id, uint16_t *relay_mask, uint32_t *last_seen_ms);
esp_err_t state_manager_apply_remote_set(uint8_t node_id, uint8_t relay_index, uint8_t value, uint16_t *command_id);
