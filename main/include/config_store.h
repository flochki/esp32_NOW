#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "app_config.h"
#include "espnow_link.h"

typedef struct {
    bool has_node_id;
    uint8_t node_id;
    bool has_role;
    app_node_role_t role;
    bool has_wifi_ssid;
    char wifi_ssid[33];
    bool has_wifi_pass;
    char wifi_pass[65];
    bool has_wifi_channel;
    uint8_t wifi_channel;
    bool has_api_token;
    char api_token[APP_TOKEN_MAX_LEN];
} config_store_update_t;

esp_err_t config_store_init(void);
esp_err_t config_store_load(app_runtime_config_t *cfg);
esp_err_t config_store_save(const app_runtime_config_t *cfg);
esp_err_t config_store_apply_update(const config_store_update_t *update, bool *out_needs_reboot);
esp_err_t config_store_save_peers(const peer_entry_t *peers, size_t count);
esp_err_t config_store_load_peers(peer_entry_t *peers, size_t max_peers, size_t *out_count);
const char *config_store_get_api_token(void);
void config_store_check_factory_reset(void);

// Custom display names for a node's relay buttons, shown on the master's dashboard.
// These are stored locally on the master only and never transmitted to peers.
esp_err_t config_store_load_relay_names(uint8_t node_id, char names[APP_MAX_RELAYS][APP_RELAY_NAME_MAX_LEN]);
esp_err_t config_store_save_relay_names(uint8_t node_id, const char names[APP_MAX_RELAYS][APP_RELAY_NAME_MAX_LEN]);
