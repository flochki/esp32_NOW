#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "app_config.h"
#include "espnow_link.h"

esp_err_t config_store_init(void);
esp_err_t config_store_load(app_runtime_config_t *cfg);
esp_err_t config_store_save(const app_runtime_config_t *cfg);
esp_err_t config_store_save_peers(const peer_entry_t *peers, size_t count);
esp_err_t config_store_load_peers(peer_entry_t *peers, size_t max_peers, size_t *out_count);
const char *config_store_get_api_token(void);
void config_store_check_factory_reset(void);
