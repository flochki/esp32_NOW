#include "provisioning.h"
#include "config_store.h"
#include "app_config.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_wifi_netif.h"
#include "esp_netif.h"
#include "esp_netif_defaults.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include <string.h>
#include <stdio.h> // Added for sscanf
#include <stdbool.h>
#include <stdlib.h>

static const char *TAG = "PROVISIONING";
static const char *MAC_PLACEHOLDER = "__DEVICE_MAC__";

static void format_mac(const uint8_t mac[6], char *out, size_t out_len) {
    snprintf(out, out_len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static bool parse_mac(const char *mac_str, uint8_t out_mac[6])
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

static const char PROVISIONING_HTML[] = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
    <title>ESP32 Provisioning</title>
    <meta name="viewport" content="width=device-width, initial-scale=1">
    <style>
        body { font-family: Arial, sans-serif; margin: 20px; background-color: #f4f4f4; }
        .container { background-color: #fff; padding: 20px; border-radius: 8px; box-shadow: 0 2px 4px rgba(0,0,0,0.1); max-width: 500px; margin: auto; }
        h1 { color: #333; }
        form { display: flex; flex-direction: column; }
        label { margin-top: 10px; font-weight: bold; }
        input, select { padding: 10px; margin-top: 5px; border-radius: 4px; border: 1px solid #ddd; }
        button { padding: 12px; margin-top: 20px; background-color: #007bff; color: white; border: none; cursor: pointer; border-radius: 4px; font-size: 16px; }
        button:hover { background-color: #0056b3; }
        .peer-config { border-top: 1px solid #eee; margin-top: 20px; padding-top: 10px; }
    </style>
</head>
<body>
    <div class="container">
        <h1>ESP32 Provisioning</h1>
        <p><strong>Device MAC:</strong> __DEVICE_MAC__</p>
        <form id="prov-form">
            <label for="node_id">Node ID (1-3):</label>
            <input type="number" id="node_id" name="node_id" min="1" max="3" required>

            <label for="role">Role:</label>
            <select id="role" name="role">
                <option value="0">Peer</option>
                <option value="1">Master</option>
            </select>

            <label for="wifi_channel">Wi-Fi Channel (1-13):</label>
            <input type="number" id="wifi_channel" name="wifi_channel" min="1" max="13" value="1" required>
            <p style="font-size: 0.9em; color: #666; margin: 6px 0 0 0;">Must match your router's fixed 2.4GHz channel (disable auto-channel in the router's settings) — otherwise peers can't reach the master over ESP-NOW.</p>

            <div id="wifi-fields">
                <label for="wifi_ssid">WiFi SSID:</label>
                <input type="text" id="wifi_ssid" name="wifi_ssid" required>

                <label for="wifi_pass">WiFi Password:</label>
                <input type="password" id="wifi_pass" name="wifi_pass">
            </div>

            <label for="api_token">API Token:</label>
            <input type="text" id="api_token" name="api_token">
            <p style="font-size: 0.9em; color: #666; margin: 6px 0 0 0;">Leave blank to allow open API access (no token required).</p>

            <div class="peer-config">
                <h3 id="peer-title">Peer Configuration</h3>
                <p id="peer-guidance" style="font-size: 0.9em; color: #666; margin: 10px 0;"></p>
                <label for="peer1_node" id="peer1-node-label">Peer 1 Node ID:</label>
                <input type="number" id="peer1_node" name="peer1_node" min="1" max="3">
                <label for="peer1_mac" id="peer1-mac-label">Peer 1 MAC:</label>
                <input type="text" id="peer1_mac" name="peer1_mac" placeholder="AA:BB:CC:DD:EE:FF">

                <div id="peer2-fields">
                    <label for="peer2_node">Peer 2 Node ID:</label>
                    <input type="number" id="peer2_node" name="peer2_node" min="1" max="3">
                    <label for="peer2_mac" id="peer2-mac-label">Peer 2 MAC:</label>
                    <input type="text" id="peer2_mac" name="peer2_mac" placeholder="AA:BB:CC:DD:EE:FF">
                </div>
            </div>

            <button type="submit">Save & Reboot</button>
        </form>
    </div>
    <script>
        function updatePeerGuidance() {
            const roleSelect = document.getElementById('role');
            const isMaster = roleSelect.value === '1';
            const guidanceDiv = document.getElementById('peer-guidance');
            const peerTitle = document.getElementById('peer-title');
            const peer1NodeLabel = document.getElementById('peer1-node-label');
            const peer1Label = document.getElementById('peer1-mac-label');
            const wifiFields = document.getElementById('wifi-fields');
            const wifiSsidInput = document.getElementById('wifi_ssid');
            const peer2Fields = document.getElementById('peer2-fields');

            wifiFields.style.display = isMaster ? '' : 'none';
            wifiSsidInput.required = isMaster;
            peer2Fields.style.display = isMaster ? '' : 'none';

            if (isMaster) {
                guidanceDiv.textContent = '✓ Master: Enter all other nodes (peers) that this master will communicate with via ESP-NOW.';
                peerTitle.textContent = 'Peer Configuration';
                peer1NodeLabel.textContent = 'Peer 1 Node ID:';
                peer1Label.textContent = 'Peer 1 MAC (other device):';
            } else {
                guidanceDiv.textContent = '✓ Peer: no Wi-Fi needed — just enter the Master’s Node ID and MAC so this device can reach it over ESP-NOW.';
                peerTitle.textContent = 'Master Configuration';
                peer1NodeLabel.textContent = 'Master Node ID:';
                peer1Label.textContent = 'Master MAC Address:';
            }
        }

        // Update guidance on role change
        document.getElementById('role').addEventListener('change', updatePeerGuidance);
        
        // Set initial guidance on page load
        window.addEventListener('load', updatePeerGuidance);

        document.getElementById('prov-form').addEventListener('submit', function(e) {
            e.preventDefault();
            const isMaster = document.getElementById('role').value === '1';
            const masterOnlyFields = new Set(['wifi_ssid', 'wifi_pass', 'peer2_node', 'peer2_mac']);
            const formData = new FormData(e.target);
            const data = {};
            const numericFields = new Set(['node_id', 'role', 'wifi_channel', 'peer1_node', 'peer2_node']);
            formData.forEach((value, key) => {
                if (!isMaster && masterOnlyFields.has(key)) {
                    return;
                }
                if (key === 'api_token') {
                    // Send even when empty so backend can disable auth explicitly.
                    data[key] = value;
                    return;
                }
                // Only include field if it has a value
                if (value) {
                    data[key] = numericFields.has(key) ? Number(value) : value;
                }
            });

            fetch('/submit', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify(data)
            }).then(response => {
                if(response.ok) {
                    alert('Configuration saved! The device will now reboot.');
                    // Disable form
                    e.target.style.opacity = '0.5';
                    e.target.querySelectorAll('input, select, button').forEach(el => el.disabled = true);
                } else {
                    alert('Failed to save configuration.');
                }
            });
        });
    </script>
</body>
</html>
)rawliteral";

static esp_err_t handle_provisioning_page(httpd_req_t *req) {
    uint8_t sta_mac[6] = {0};
    uint8_t ap_mac[6] = {0};
    char mac_str[18] = "Unavailable";
    if (esp_wifi_get_mac(WIFI_IF_STA, sta_mac) == ESP_OK) {
        format_mac(sta_mac, mac_str, sizeof(mac_str));
    } else if (esp_wifi_get_mac(WIFI_IF_AP, ap_mac) == ESP_OK) {
        format_mac(ap_mac, mac_str, sizeof(mac_str));
    }

    const char *placeholder = strstr(PROVISIONING_HTML, MAC_PLACEHOLDER);
    if (!placeholder) {
        return httpd_resp_send(req, PROVISIONING_HTML, HTTPD_RESP_USE_STRLEN);
    }

    esp_err_t err = httpd_resp_send_chunk(req, PROVISIONING_HTML, placeholder - PROVISIONING_HTML);
    if (err != ESP_OK) {
        return err;
    }

    err = httpd_resp_sendstr_chunk(req, mac_str);
    if (err != ESP_OK) {
        return err;
    }

    err = httpd_resp_sendstr_chunk(req, placeholder + strlen(MAC_PLACEHOLDER));
    if (err != ESP_OK) {
        return err;
    }

    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t handle_provisioning_submit(httpd_req_t *req) {
    int ret, remaining = req->content_len;

    if (remaining <= 0 || remaining > 4096) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Request too large");
        return ESP_FAIL;
    }

    char *buf = (char *)calloc(1, (size_t)remaining + 1);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }

    int total = 0;
    while (remaining > 0) {
        ret = httpd_req_recv(req, buf + total, remaining);
        if (ret <= 0) {
            free(buf);
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                httpd_resp_send_408(req);
            }
            return ESP_FAIL;
        }
        total += ret;
        remaining -= ret;
    }
    buf[total] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    app_runtime_config_t temp_cfg;
    config_store_load(&temp_cfg); // Load defaults

    // Clear sensitive fields before applying new ones
    memset(temp_cfg.wifi_ssid, 0, sizeof(temp_cfg.wifi_ssid));
    memset(temp_cfg.wifi_pass, 0, sizeof(temp_cfg.wifi_pass));
    memset(temp_cfg.api_token, 0, sizeof(temp_cfg.api_token));

    cJSON *item;
    item = cJSON_GetObjectItem(root, "node_id");
    if (cJSON_IsNumber(item)) temp_cfg.node_id = (uint8_t)item->valueint;

    item = cJSON_GetObjectItem(root, "role");
    if (cJSON_IsNumber(item)) temp_cfg.role = (app_node_role_t)item->valueint;

    item = cJSON_GetObjectItem(root, "wifi_ssid");
    if (cJSON_IsString(item)) strncpy(temp_cfg.wifi_ssid, item->valuestring, sizeof(temp_cfg.wifi_ssid) - 1);

    item = cJSON_GetObjectItem(root, "wifi_pass");
    if (cJSON_IsString(item)) strncpy(temp_cfg.wifi_pass, item->valuestring, sizeof(temp_cfg.wifi_pass) - 1);

    item = cJSON_GetObjectItem(root, "api_token");
    if (cJSON_IsString(item)) strncpy(temp_cfg.api_token, item->valuestring, sizeof(temp_cfg.api_token) - 1);

    item = cJSON_GetObjectItem(root, "wifi_channel");
    if (cJSON_IsNumber(item)) temp_cfg.wifi_channel = (uint8_t)item->valueint;

    peer_entry_t peers[APP_MAX_PEERS] = {0};
    size_t peer_count = 0;
    for (size_t i = 1; i <= 2; ++i) {
        char key_node[24] = {0};
        char key_mac[24] = {0};
        snprintf(key_node, sizeof(key_node), "peer%u_node", (unsigned)i);
        snprintf(key_mac, sizeof(key_mac), "peer%u_mac", (unsigned)i);

        cJSON *peer_node = cJSON_GetObjectItem(root, key_node);
        cJSON *peer_mac = cJSON_GetObjectItem(root, key_mac);
        if (!cJSON_IsNumber(peer_node) || !cJSON_IsString(peer_mac)) {
            continue;
        }

        uint8_t node_id = (uint8_t)peer_node->valueint;
        if (node_id == 0 || node_id > APP_MAX_NODES || node_id == temp_cfg.node_id) {
            continue;
        }

        uint8_t mac[6] = {0};
        if (!parse_mac(peer_mac->valuestring, mac)) {
            continue;
        }

        peers[peer_count].node_id = node_id;
        memcpy(peers[peer_count].mac, mac, sizeof(mac));
        peer_count++;
    }

    cJSON_Delete(root);

    esp_err_t cfg_err = config_store_save(&temp_cfg);
    esp_err_t peer_err = config_store_save_peers(peers, peer_count);
    if (cfg_err == ESP_OK && peer_err == ESP_OK) {
        httpd_resp_send(req, "OK", HTTPD_RESP_USE_STRLEN);
        // Reboot after a short delay to allow response to be sent
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    } else {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save config");
        return ESP_FAIL;
    }

    return ESP_OK;
}

bool provisioning_needed(void) {
    app_runtime_config_t cfg;
    config_store_load(&cfg);

    if (cfg.provisioned) {
        return false;
    }

    // Backward compat: devices provisioned before the "provisioned" flag existed
    // (Peers included, since they used to be required to submit a real WiFi SSID
    // too) already have a non-default node_id/SSID, so they're not stuck here.
    if (cfg.node_id != 0 && strcmp(cfg.wifi_ssid, APP_DEFAULT_WIFI_SSID) != 0) {
        return false;
    }

    return true;
}

esp_err_t provisioning_start(void) {
    ESP_LOGI(TAG, "Starting provisioning mode");

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Manually construct the AP netif (esp_netif_create_default_wifi_ap is not
    // present in this build's libesp_wifi.a, so we do it the explicit way).
    esp_netif_config_t ap_cfg = ESP_NETIF_DEFAULT_WIFI_AP();
    esp_netif_t *ap_netif = esp_netif_new(&ap_cfg);
    if (!ap_netif) {
        ESP_LOGE(TAG, "Failed to create AP netif");
        return ESP_FAIL;
    }
    ESP_ERROR_CHECK(esp_netif_attach_wifi_ap(ap_netif));
    ESP_ERROR_CHECK(esp_wifi_set_default_wifi_ap_handlers());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = "ESP32-Provision",
            .ssid_len = strlen("ESP32-Provision"),
            .channel = 1,
            .password = "password",
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK
        },
    };
    if (strlen((char *)wifi_config.ap.password) == 0) {
        wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    uint8_t sta_mac[6] = {0};
    uint8_t ap_mac[6] = {0};
    char mac_str[18] = "Unavailable";
    if (esp_wifi_get_mac(WIFI_IF_STA, sta_mac) == ESP_OK) {
        format_mac(sta_mac, mac_str, sizeof(mac_str));
    } else if (esp_wifi_get_mac(WIFI_IF_AP, ap_mac) == ESP_OK) {
        format_mac(ap_mac, mac_str, sizeof(mac_str));
    }

    httpd_handle_t server = NULL;
    httpd_config_t server_config = HTTPD_DEFAULT_CONFIG();
    server_config.uri_match_fn = httpd_uri_match_wildcard;

    if (httpd_start(&server, &server_config) == ESP_OK) {
        httpd_uri_t root_uri = {
            .uri = "/",
            .method = HTTP_GET,
            .handler = handle_provisioning_page,
        };
        httpd_register_uri_handler(server, &root_uri);

        httpd_uri_t submit_uri = {
            .uri = "/submit",
            .method = HTTP_POST,
            .handler = handle_provisioning_submit,
        };
        httpd_register_uri_handler(server, &submit_uri);
    }

    ESP_LOGI(TAG, "Provisioning server started. Connect to 'ESP32-Provision' and go to http://192.168.4.1");
    ESP_LOGI(TAG, "Provisioning device MAC (STA/ESP-NOW): %s", mac_str);

    return ESP_OK;
}
