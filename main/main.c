#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_ip_addr.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/rmt_tx.h"

#include "app_config.h"
#include "config_store.h"
#include "espnow_link.h"
#include "http_server.h"
#include "relay_driver.h"
#include "state_manager.h"
#include "touch_driver.h"
#include "provisioning.h"

static const char *TAG = "app_main";
static const uint32_t WIFI_RETRY_INTERVAL_MS = 60000;
static const uint32_t HEARTBEAT_INTERVAL_MS = 60000;

static bool s_is_master = false;
static bool s_wifi_connected = false;
static bool s_wifi_should_connect = false;
static TickType_t s_next_wifi_retry_tick = 0;
static TickType_t s_next_heartbeat_tick = 0;
static char s_wifi_ssid[33] = {0};
static char s_wifi_pass[65] = {0};
static uint8_t s_wifi_channel = 0;

static void master_wifi_connect_with_log(const char *reason)
{
    if (!s_wifi_should_connect) {
        return;
    }

    ESP_LOGI(TAG, "Master Wi-Fi connect attempt (%s), SSID='%s', Password='%s'",
             reason, s_wifi_ssid, s_wifi_pass);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_connect failed err=0x%x", (unsigned)err);
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (!s_is_master) {
        return;
    }

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Master Wi-Fi STA started");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "Master Wi-Fi associated to AP");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
        s_wifi_connected = false;
        s_next_wifi_retry_tick = xTaskGetTickCount() + pdMS_TO_TICKS(WIFI_RETRY_INTERVAL_MS);
        ESP_LOGW(TAG, "Master Wi-Fi disconnected (reason=%u); retry in 60s", disc ? (unsigned)disc->reason : 0U);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        s_wifi_connected = true;
        ESP_LOGI(TAG, "Master Wi-Fi connected, got IP: " IPSTR, IP2STR(&event->ip_info.ip));

        uint8_t actual_channel = 0;
        wifi_second_chan_t second_channel = WIFI_SECOND_CHAN_NONE;
        if (s_wifi_channel != 0 && esp_wifi_get_channel(&actual_channel, &second_channel) == ESP_OK &&
            actual_channel != s_wifi_channel) {
            ESP_LOGW(TAG,
                     "Router is on channel %u but the configured Wi-Fi Channel setting is %u; "
                     "peers pinned to %u won't reach this master over ESP-NOW. Update the Wi-Fi "
                     "Channel setting (or lock the router to channel %u) so they match.",
                     (unsigned)actual_channel, (unsigned)s_wifi_channel, (unsigned)s_wifi_channel,
                     (unsigned)actual_channel);
        }
    }
}

static esp_err_t wifi_init_sta(const app_runtime_config_t *cfg)
{
    s_is_master = (cfg->role == ROLE_MASTER);
    s_wifi_connected = false;
    s_wifi_should_connect = (cfg->wifi_ssid[0] != '\0' && strcmp(cfg->wifi_ssid, APP_DEFAULT_WIFI_SSID) != 0);
    s_next_wifi_retry_tick = 0;
    strncpy(s_wifi_ssid, cfg->wifi_ssid, sizeof(s_wifi_ssid) - 1);
    strncpy(s_wifi_pass, cfg->wifi_pass, sizeof(s_wifi_pass) - 1);
    s_wifi_channel = cfg->wifi_channel;

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "esp_netif_init failed");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop create failed");
    esp_netif_create_default_wifi_sta();

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL), TAG, "wifi event register failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL), TAG, "ip event register failed");

    wifi_init_config_t wifi_init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&wifi_init_cfg), TAG, "esp_wifi_init failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode failed");

    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, cfg->wifi_ssid, sizeof(wifi_cfg.sta.ssid) - 1);
    strncpy((char *)wifi_cfg.sta.password, cfg->wifi_pass, sizeof(wifi_cfg.sta.password) - 1);

    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg), TAG, "set wifi config failed");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start failed");

    if (s_is_master && s_wifi_should_connect) {
        ESP_LOGI(TAG, "Master configured to connect SSID: %s, Password: %s", cfg->wifi_ssid, cfg->wifi_pass);
        master_wifi_connect_with_log("startup");
        s_next_wifi_retry_tick = xTaskGetTickCount() + pdMS_TO_TICKS(WIFI_RETRY_INTERVAL_MS);
    } else if (s_is_master) {
        ESP_LOGW(TAG, "Master Wi-Fi SSID is not configured; skipping connection attempts");
    } else if (s_wifi_channel >= 1 && s_wifi_channel <= 13) {
        // Peers never associate to an AP, so nothing else would put them on
        // the same channel as the master. Pin it explicitly here instead.
        esp_err_t chan_err = esp_wifi_set_channel(s_wifi_channel, WIFI_SECOND_CHAN_NONE);
        if (chan_err == ESP_OK) {
            ESP_LOGI(TAG, "Peer pinned to Wi-Fi channel %u for ESP-NOW", (unsigned)s_wifi_channel);
        } else {
            ESP_LOGW(TAG, "Failed to set Wi-Fi channel %u: err=0x%x", (unsigned)s_wifi_channel, (unsigned)chan_err);
        }
    } else {
        ESP_LOGW(TAG, "No Wi-Fi Channel configured; peer will sit on its default channel and may not reach the master over ESP-NOW");
    }

    return ESP_OK;
}

static void on_config_push(const uint8_t *mac, const protocol_config_frame_t *frame)
{
    (void)mac;

    app_runtime_config_t cur_cfg;
    config_store_load(&cur_cfg);

    if (frame->target_node != cur_cfg.node_id) {
        return;
    }

    bool auth_bootstrap = (cur_cfg.api_token[0] == '\0' || strcmp(cur_cfg.api_token, APP_DEFAULT_API_TOKEN) == 0);
    if (!auth_bootstrap && strcmp(frame->api_token, cur_cfg.api_token) != 0) {
        ESP_LOGW(TAG, "Rejected config push from node=%u: API token mismatch", frame->source_node);
        return;
    }

    config_store_update_t update = {
        .has_api_token = true,
    };
    strncpy(update.api_token, frame->api_token, sizeof(update.api_token) - 1);

    if (frame->fields_present & PROTOCOL_CONFIG_FIELD_NODE_ID) {
        update.has_node_id = true;
        update.node_id = frame->new_node_id;
    }
    if (frame->fields_present & PROTOCOL_CONFIG_FIELD_ROLE) {
        update.has_role = true;
        update.role = (frame->new_role == (uint8_t)ROLE_MASTER) ? ROLE_MASTER : ROLE_PEER;
    }
    if (frame->fields_present & PROTOCOL_CONFIG_FIELD_WIFI_SSID) {
        update.has_wifi_ssid = true;
        strncpy(update.wifi_ssid, frame->wifi_ssid, sizeof(update.wifi_ssid) - 1);
    }
    if (frame->fields_present & PROTOCOL_CONFIG_FIELD_WIFI_PASS) {
        update.has_wifi_pass = true;
        strncpy(update.wifi_pass, frame->wifi_pass, sizeof(update.wifi_pass) - 1);
    }
    if (frame->fields_present & PROTOCOL_CONFIG_FIELD_WIFI_CHANNEL) {
        update.has_wifi_channel = true;
        update.wifi_channel = frame->new_wifi_channel;
    }

    bool needs_reboot = false;
    esp_err_t err = config_store_apply_update(&update, &needs_reboot);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to apply pushed config: err=0x%x", (unsigned)err);
        return;
    }

    if (frame->fields_present & PROTOCOL_CONFIG_FIELD_PEERS) {
        peer_entry_t peers[APP_MAX_PEERS] = {0};
        size_t peer_count = 0;
        for (size_t i = 0; i < frame->peer_count && i < 2; ++i) {
            if (frame->peer_node[i] == 0 || frame->peer_node[i] > APP_MAX_NODES) {
                continue;
            }
            peers[peer_count].node_id = frame->peer_node[i];
            memcpy(peers[peer_count].mac, frame->peer_mac[i], 6);
            peer_count++;
        }
        config_store_save_peers(peers, peer_count);

        if (!needs_reboot) {
            for (size_t i = 0; i < peer_count; ++i) {
                espnow_add_peer(peers[i].mac, peers[i].node_id);
            }
        }
    }

    protocol_frame_t ack = protocol_make_ack(espnow_get_local_node_id(), frame->source_node, frame->command_id, 0);
    uint8_t peer_mac[6] = {0};
    if (espnow_find_peer_mac(frame->source_node, peer_mac)) {
        espnow_send_cmd(peer_mac, &ack);
    }

    ESP_LOGI(TAG, "Applied config push from node=%u (reboot=%d)", frame->source_node, (int)needs_reboot);

    if (needs_reboot) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }
}

static void onboard_led_off(void)
{
    rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = APP_ONBOARD_LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = 64,
        .trans_queue_depth = 1,
    };
    rmt_channel_handle_t tx_chan = NULL;
    if (rmt_new_tx_channel(&tx_cfg, &tx_chan) != ESP_OK) {
        return;
    }

    rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = { .level0 = 1, .duration0 = 3U, .level1 = 0, .duration1 = 9U },
        .bit1 = { .level0 = 1, .duration0 = 9U, .level1 = 0, .duration1 = 3U },
        .flags.msb_first = 1,
    };
    rmt_encoder_handle_t enc = NULL;
    if (rmt_new_bytes_encoder(&enc_cfg, &enc) != ESP_OK) {
        rmt_del_channel(tx_chan);
        return;
    }

    rmt_enable(tx_chan);
    uint8_t grb_off[3] = {0, 0, 0};
    rmt_transmit_config_t tx_config = { .loop_count = 0 };
    if (rmt_transmit(tx_chan, enc, grb_off, sizeof(grb_off), &tx_config) == ESP_OK) {
        rmt_tx_wait_all_done(tx_chan, pdMS_TO_TICKS(100));
    }
    rmt_disable(tx_chan);
    rmt_del_encoder(enc);
    rmt_del_channel(tx_chan);
}

void app_main(void)
{
    onboard_led_off();

    ESP_ERROR_CHECK(config_store_init());

#if APP_FACTORY_RESET_ENABLED
    config_store_check_factory_reset();
#endif

    if (provisioning_needed()) {
        ESP_LOGI(TAG, "Provisioning is needed. Starting provisioning server.");
        ESP_ERROR_CHECK(provisioning_start());
        // The device will reboot after provisioning is complete.
        // We can just loop here.
        while(1) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    ESP_LOGI(TAG, "Device is already provisioned. Starting application.");

    app_runtime_config_t app_cfg;
    ESP_ERROR_CHECK(config_store_load(&app_cfg));

    ESP_LOGI(TAG, "Node ID: %u, Role: %s", app_cfg.node_id, app_cfg.role == ROLE_MASTER ? "Master" : "Peer");
    ESP_LOGI(TAG, "WiFi SSID: %s, Password: %s", app_cfg.wifi_ssid, app_cfg.wifi_pass);

    ESP_ERROR_CHECK(wifi_init_sta(&app_cfg));
    ESP_ERROR_CHECK(espnow_link_init(app_cfg.node_id, state_manager_on_rx_frame));
    espnow_link_set_config_handler(on_config_push);

    // Load and register configured peers
    peer_entry_t peers[APP_MAX_PEERS];
    size_t peer_count = 0;
    if (config_store_load_peers(peers, APP_MAX_PEERS, &peer_count) == ESP_OK && peer_count > 0) {
        ESP_LOGI(TAG, "Loading %u configured peers", (unsigned)peer_count);
        for (size_t i = 0; i < peer_count; i++) {
            esp_err_t err = espnow_add_peer(peers[i].mac, peers[i].node_id);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Failed to add peer node=%u err=0x%x", peers[i].node_id, (unsigned)err);
            } else {
                ESP_LOGI(TAG, "Peer %u in memory: node=%u MAC=%02X:%02X:%02X:%02X:%02X:%02X",
                         (unsigned)(i + 1), peers[i].node_id,
                         peers[i].mac[0], peers[i].mac[1], peers[i].mac[2],
                         peers[i].mac[3], peers[i].mac[4], peers[i].mac[5]);
            }
        }
    } else {
        ESP_LOGW(TAG, "No peers configured; ESP-NOW communication will be limited");
    }

    if (app_cfg.role == ROLE_MASTER) {
        ESP_ERROR_CHECK(http_server_start());
    }

    ESP_ERROR_CHECK(relay_driver_init());

    state_manager_init_t sm_cfg = {
        .node_id = app_cfg.node_id,
        .role    = app_cfg.role,
    };
    ESP_ERROR_CHECK(state_manager_init(&sm_cfg));
    ESP_ERROR_CHECK(touch_driver_init());

    s_next_heartbeat_tick = xTaskGetTickCount() + pdMS_TO_TICKS(HEARTBEAT_INTERVAL_MS);

    while (1) {
        state_manager_process_touch();

        TickType_t now = xTaskGetTickCount();

        if (app_cfg.role == ROLE_MASTER && s_wifi_should_connect && !s_wifi_connected) {
            if (now >= s_next_wifi_retry_tick) {
                ESP_LOGW(TAG, "Master not connected to SSID; retrying now");
                master_wifi_connect_with_log("periodic-retry");
                s_next_wifi_retry_tick = now + pdMS_TO_TICKS(WIFI_RETRY_INTERVAL_MS);
            }
        }

        // Send heartbeat every 60 seconds to all peers
        if (now >= s_next_heartbeat_tick) {
            ESP_LOGI(TAG, "Sending heartbeat to peers (node=%u)", app_cfg.node_id);
            protocol_frame_t hb_frame = {
                .magic = PROTOCOL_MAGIC,
                .version = PROTOCOL_VERSION,
                .cmd_type = CMD_HEARTBEAT,
                .source_node = app_cfg.node_id,
                .target_node = 0,
                .relay_index = 0xFF,
                .command_id = 0,
                .relay_mask = 0,
                .relay_value = 0,
                .reserved = 0,
                .timestamp_ms = (uint32_t)(esp_timer_get_time() / 1000ULL),
            };
            espnow_broadcast_cmd(&hb_frame);
            s_next_heartbeat_tick = now + pdMS_TO_TICKS(HEARTBEAT_INTERVAL_MS);
        }

        espnow_retry_unacked();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
