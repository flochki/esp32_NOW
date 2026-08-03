#include "config_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "config_store";
static app_runtime_config_t s_cfg;

#define DOUBLE_RESET_MAGIC 0xD0B1E5E7UL

#if APP_DOUBLE_RESET_ENABLED
RTC_NOINIT_ATTR static uint32_t s_double_reset_magic;
static esp_timer_handle_t s_double_reset_clear_timer;

static void double_reset_clear_timer_cb(void *arg)
{
    (void)arg;
    s_double_reset_magic = 0;
}
#endif

static bool parse_mac_string(const char *mac_str, uint8_t out_mac[6])
{
    if (!mac_str || !out_mac) {
        return false;
    }

    unsigned mac[6] = {0};
    if (sscanf(mac_str, "%2x:%2x:%2x:%2x:%2x:%2x", &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5]) != 6) {
        return false;
    }

    for (size_t i = 0; i < 6; ++i) {
        out_mac[i] = (uint8_t)mac[i];
    }

    return true;
}

static void format_mac_string(const uint8_t mac[6], char *out, size_t out_len)
{
    snprintf(out, out_len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

esp_err_t config_store_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }

#if APP_DOUBLE_RESET_ENABLED
    if (err == ESP_OK) {
        if (s_double_reset_magic == DOUBLE_RESET_MAGIC) {
            ESP_LOGW(TAG, "Double reset detected. Erasing NVS app config...");
            s_double_reset_magic = 0;

            nvs_handle_t handle;
            if (nvs_open("app_cfg", NVS_READWRITE, &handle) == ESP_OK) {
                nvs_erase_all(handle);
                nvs_commit(handle);
                nvs_close(handle);
            }

            ESP_LOGW(TAG, "Config erased by double reset. Rebooting...");
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        }

        s_double_reset_magic = DOUBLE_RESET_MAGIC;

        if (!s_double_reset_clear_timer) {
            const esp_timer_create_args_t timer_args = {
                .callback = double_reset_clear_timer_cb,
                .arg = NULL,
                .dispatch_method = ESP_TIMER_TASK,
                .name = "dblrst_clr",
                .skip_unhandled_events = true,
            };
            if (esp_timer_create(&timer_args, &s_double_reset_clear_timer) != ESP_OK) {
                s_double_reset_clear_timer = NULL;
            }
        }

        if (s_double_reset_clear_timer) {
            esp_timer_stop(s_double_reset_clear_timer);
            esp_timer_start_once(s_double_reset_clear_timer, (uint64_t)APP_DOUBLE_RESET_WINDOW_MS * 1000ULL);
        }
    }
#endif

    return err;
}

esp_err_t config_store_load(app_runtime_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.node_id = 1;
    s_cfg.role = ROLE_PEER;
    strncpy(s_cfg.wifi_ssid, APP_DEFAULT_WIFI_SSID, sizeof(s_cfg.wifi_ssid) - 1);
    strncpy(s_cfg.wifi_pass, APP_DEFAULT_WIFI_PASS, sizeof(s_cfg.wifi_pass) - 1);
    strncpy(s_cfg.api_token, APP_DEFAULT_API_TOKEN, sizeof(s_cfg.api_token) - 1);
    s_cfg.wifi_channel = 1;

    nvs_handle_t handle;
    esp_err_t err = nvs_open("app_cfg", NVS_READONLY, &handle);
    if (err == ESP_OK) {
        uint8_t node_id = s_cfg.node_id;
        uint8_t role = (uint8_t)s_cfg.role;

        nvs_get_u8(handle, "node_id", &node_id);
        nvs_get_u8(handle, "role", &role);

        s_cfg.node_id = node_id;
        s_cfg.role = (role == (uint8_t)ROLE_MASTER) ? ROLE_MASTER : ROLE_PEER;

        size_t len = sizeof(s_cfg.wifi_ssid);
        nvs_get_str(handle, "wifi_ssid", s_cfg.wifi_ssid, &len);

        len = sizeof(s_cfg.wifi_pass);
        nvs_get_str(handle, "wifi_pass", s_cfg.wifi_pass, &len);

        len = sizeof(s_cfg.api_token);
        nvs_get_str(handle, "api_token", s_cfg.api_token, &len);

        nvs_get_u8(handle, "wifi_channel", &s_cfg.wifi_channel);

        uint8_t provisioned = 0;
        nvs_get_u8(handle, "provisioned", &provisioned);
        s_cfg.provisioned = (provisioned != 0);

        nvs_close(handle);
    } else {
        ESP_LOGW(TAG, "using defaults; NVS app_cfg not found");
    }

    *cfg = s_cfg;
    return ESP_OK;
}

esp_err_t config_store_save(const app_runtime_config_t *cfg)
{
    if (!cfg) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open("app_cfg", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_ERROR_CHECK(nvs_set_u8(handle, "node_id", cfg->node_id));
    ESP_ERROR_CHECK(nvs_set_u8(handle, "role", (uint8_t)cfg->role));
    ESP_ERROR_CHECK(nvs_set_str(handle, "wifi_ssid", cfg->wifi_ssid));
    ESP_ERROR_CHECK(nvs_set_str(handle, "wifi_pass", cfg->wifi_pass));
    ESP_ERROR_CHECK(nvs_set_str(handle, "api_token", cfg->api_token));
    ESP_ERROR_CHECK(nvs_set_u8(handle, "wifi_channel", cfg->wifi_channel));
    ESP_ERROR_CHECK(nvs_set_u8(handle, "provisioned", 1));

    err = nvs_commit(handle);
    nvs_close(handle);

    if (err == ESP_OK) {
        s_cfg = *cfg;
        s_cfg.provisioned = true;
        ESP_LOGI(TAG, "config saved to NVS");
    } else {
        ESP_LOGE(TAG, "nvs_commit failed: %s", esp_err_to_name(err));
    }

    return err;
}

esp_err_t config_store_apply_update(const config_store_update_t *update, bool *out_needs_reboot)
{
    if (!update) {
        return ESP_ERR_INVALID_ARG;
    }

    app_runtime_config_t old_cfg;
    config_store_load(&old_cfg);

    app_runtime_config_t new_cfg = old_cfg;

    if (update->has_node_id) {
        new_cfg.node_id = update->node_id;
    }
    if (update->has_role) {
        new_cfg.role = update->role;
    }
    if (update->has_wifi_ssid) {
        strncpy(new_cfg.wifi_ssid, update->wifi_ssid, sizeof(new_cfg.wifi_ssid) - 1);
        new_cfg.wifi_ssid[sizeof(new_cfg.wifi_ssid) - 1] = '\0';
    }
    if (update->has_wifi_pass) {
        strncpy(new_cfg.wifi_pass, update->wifi_pass, sizeof(new_cfg.wifi_pass) - 1);
        new_cfg.wifi_pass[sizeof(new_cfg.wifi_pass) - 1] = '\0';
    }
    if (update->has_api_token) {
        strncpy(new_cfg.api_token, update->api_token, sizeof(new_cfg.api_token) - 1);
        new_cfg.api_token[sizeof(new_cfg.api_token) - 1] = '\0';
    }
    if (update->has_wifi_channel) {
        new_cfg.wifi_channel = update->wifi_channel;
    }

    if (out_needs_reboot) {
        *out_needs_reboot = (new_cfg.node_id != old_cfg.node_id) ||
                             (new_cfg.role != old_cfg.role) ||
                             (strcmp(new_cfg.wifi_ssid, old_cfg.wifi_ssid) != 0) ||
                             (strcmp(new_cfg.wifi_pass, old_cfg.wifi_pass) != 0) ||
                             (new_cfg.wifi_channel != old_cfg.wifi_channel);
    }

    return config_store_save(&new_cfg);
}

esp_err_t config_store_save_peers(const peer_entry_t *peers, size_t count)
{
    if (count > APP_MAX_PEERS || (count > 0 && !peers)) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open("app_cfg", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }

    for (size_t i = 0; i < APP_MAX_PEERS; ++i) {
        char key_node[24] = {0};
        char key_mac[24] = {0};
        snprintf(key_node, sizeof(key_node), "peer%u_node", (unsigned)(i + 1));
        snprintf(key_mac, sizeof(key_mac), "peer%u_mac", (unsigned)(i + 1));
        nvs_erase_key(handle, key_node);
        nvs_erase_key(handle, key_mac);
    }

    for (size_t i = 0; i < count; ++i) {
        if (peers[i].node_id == 0 || peers[i].node_id > APP_MAX_NODES) {
            nvs_close(handle);
            return ESP_ERR_INVALID_ARG;
        }

        char key_node[24] = {0};
        char key_mac[24] = {0};
        char mac_str[20] = {0};
        snprintf(key_node, sizeof(key_node), "peer%u_node", (unsigned)(i + 1));
        snprintf(key_mac, sizeof(key_mac), "peer%u_mac", (unsigned)(i + 1));
        format_mac_string(peers[i].mac, mac_str, sizeof(mac_str));

        ESP_ERROR_CHECK(nvs_set_u8(handle, key_node, peers[i].node_id));
        ESP_ERROR_CHECK(nvs_set_str(handle, key_mac, mac_str));
    }

    err = nvs_commit(handle);
    nvs_close(handle);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "peer config saved to NVS (%u peers)", (unsigned)count);
    } else {
        ESP_LOGE(TAG, "peer config commit failed: %s", esp_err_to_name(err));
    }

    return err;
}

esp_err_t config_store_load_peers(peer_entry_t *peers, size_t max_peers, size_t *out_count)
{
    if (!peers || max_peers == 0 || !out_count) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_count = 0;

    nvs_handle_t handle;
    esp_err_t err = nvs_open("app_cfg", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no NVS peer config found in app_cfg");
        return ESP_OK;
    }

    for (size_t i = 0; i < max_peers; ++i) {
        char key_node[24] = {0};
        char key_mac[24] = {0};
        snprintf(key_node, sizeof(key_node), "peer%u_node", (unsigned)(i + 1));
        snprintf(key_mac, sizeof(key_mac), "peer%u_mac", (unsigned)(i + 1));

        uint8_t node_id = 0;
        if (nvs_get_u8(handle, key_node, &node_id) != ESP_OK || node_id == 0 || node_id > APP_MAX_NODES) {
            continue;
        }

        char mac_str[20] = {0};
        size_t len = sizeof(mac_str);
        if (nvs_get_str(handle, key_mac, mac_str, &len) != ESP_OK) {
            continue;
        }

        uint8_t mac[6] = {0};
        if (!parse_mac_string(mac_str, mac)) {
            ESP_LOGW(TAG, "invalid mac format for %s", key_mac);
            continue;
        }

        peers[*out_count].node_id = node_id;
        memcpy(peers[*out_count].mac, mac, sizeof(mac));
        (*out_count)++;

        if (*out_count >= max_peers) {
            break;
        }
    }

    nvs_close(handle);
    return ESP_OK;
}

const char *config_store_get_api_token(void)
{
    return s_cfg.api_token;
}

esp_err_t config_store_load_relay_names(uint8_t node_id, char names[APP_MAX_RELAYS][APP_RELAY_NAME_MAX_LEN])
{
    if (!names || node_id == 0 || node_id > APP_MAX_NODES) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(names, 0, APP_MAX_RELAYS * APP_RELAY_NAME_MAX_LEN);

    nvs_handle_t handle;
    esp_err_t err = nvs_open("app_cfg", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return ESP_OK;
    }

    char key[24] = {0};
    snprintf(key, sizeof(key), "rlynm%u", (unsigned)node_id);

    size_t len = APP_MAX_RELAYS * APP_RELAY_NAME_MAX_LEN;
    nvs_get_blob(handle, key, names, &len);

    nvs_close(handle);
    return ESP_OK;
}

esp_err_t config_store_save_relay_names(uint8_t node_id, const char names[APP_MAX_RELAYS][APP_RELAY_NAME_MAX_LEN])
{
    if (!names || node_id == 0 || node_id > APP_MAX_NODES) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open("app_cfg", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }

    char key[24] = {0};
    snprintf(key, sizeof(key), "rlynm%u", (unsigned)node_id);

    err = nvs_set_blob(handle, key, names, APP_MAX_RELAYS * APP_RELAY_NAME_MAX_LEN);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "relay names saved for node=%u", (unsigned)node_id);
    } else {
        ESP_LOGE(TAG, "relay names save failed: %s", esp_err_to_name(err));
    }

    return err;
}

void config_store_check_factory_reset(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << APP_FACTORY_RESET_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);

    int level = gpio_get_level(APP_FACTORY_RESET_GPIO);
    ESP_LOGI(TAG, "Factory reset check pin=%d level=%d hold_ms=%d",
             APP_FACTORY_RESET_GPIO, level, APP_FACTORY_RESET_HOLD_MS);

    if (level == 0) {
        ESP_LOGW(TAG, "Factory reset GPIO held low, checking hold time...");
        vTaskDelay(pdMS_TO_TICKS(APP_FACTORY_RESET_HOLD_MS));

        if (gpio_get_level(APP_FACTORY_RESET_GPIO) == 0) {
            ESP_LOGW(TAG, "Factory reset triggered! Erasing NVS config...");
            nvs_handle_t handle;
            if (nvs_open("app_cfg", NVS_READWRITE, &handle) == ESP_OK) {
                nvs_erase_all(handle);
                nvs_commit(handle);
                nvs_close(handle);
            }
            ESP_LOGW(TAG, "Config erased. Rebooting into provisioning mode...");
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
    }

    gpio_reset_pin(APP_FACTORY_RESET_GPIO);
}
