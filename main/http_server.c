#include "http_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "config_store.h"
#include "espnow_link.h"
#include "state_manager.h"

static const char *TAG = "http_server";
static httpd_handle_t s_server;

static bool http_auth_check(httpd_req_t *req);
static esp_err_t send_json(httpd_req_t *req, cJSON *root);

static void format_mac(const uint8_t mac[6], char *out, size_t out_len)
{
    snprintf(out, out_len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static const char DASHBOARD_HTML[] =
    "<!doctype html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>ESP32 Relay Dashboard</title>"
    "<style>*{box-sizing:border-box}body{font-family:Arial,sans-serif;margin:16px;max-width:900px}"
    ".row{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin:8px 0}"
    "#token{flex:1 1 200px;min-width:0;padding:8px}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(110px,1fr));gap:8px}"
    "button{padding:10px 8px;border:1px solid #ccc;border-radius:6px;background:#f5f5f5;cursor:pointer;font-size:14px}"
    "button.on{background:#c8f7c5} button.off{background:#ffd1d1}"
    "h2{margin-top:20px;word-break:break-word} .muted{color:#666;font-size:12px}"
    "@media (max-width:480px){body{margin:10px}.grid{grid-template-columns:repeat(auto-fill,minmax(90px,1fr))}}"
    "</style></head><body>"
    "<h1>ESP32-S3 Relays</h1>"
    "<div class='row'><label>API Token</label><input id='token' type='password'>"
    "<button onclick='refreshNodes()'>Refresh</button>"
    "<a href='/settings'>Change Settings</a></div>"
    "<div class='muted'>Dashboard calls master API endpoints. Token is sent only in request headers.</div>"
    "<div id='nodes'></div>"
    "<script>"
    "async function api(path,opt={}){"
    " const t=document.getElementById('token').value||'';"
    " const h=Object.assign({'X-API-Token':t},opt.headers||{});"
    " const r=await fetch(path,Object.assign({},opt,{headers:h}));"
    " if(!r.ok){throw new Error(await r.text())}"
    " return r.json();"
    "}"
    "function relayOn(mask,i){return ((mask>>>i)&1)===1;}"
    "async function toggle(nodeId,idx,current){"
    " await api('/api/v1/relays',{method:'POST',headers:{'Content-Type':'application/json'},"
    " body:JSON.stringify({node_id:nodeId,relay_index:idx,value:current?0:1})});"
    " await refreshNodes();"
    "}"
    "let _refreshBusy=false;"
    "async function refreshNodes(showLoading=true){"
    " const host=document.getElementById('nodes');"
    " if(_refreshBusy){return;}"
    " _refreshBusy=true;"
    " if(showLoading && !host.innerHTML){host.innerHTML='Loading...';}"
    " try{"
    "  const data=await api('/api/v1/nodes');"
    "  host.innerHTML='';"
    "  data.nodes.forEach(n=>{"
    "   const sec=document.createElement('section');"
    "   const configureLink=n.is_local?'':` · <a href='/settings?node=${n.node_id}'>Configure</a>`;"
    "   sec.innerHTML=`<h2>Node ${n.node_id}</h2><div class='muted'>MAC: ${n.mac}${configureLink}</div><div class='muted'>Last seen: ${n.last_seen_ms} ms</div>`;"
    "   const grid=document.createElement('div'); grid.className='grid';"
    "   for(let i=0;i<16;i++){"
    "    const on=relayOn(n.relay_mask,i);"
    "    const b=document.createElement('button');"
    "    b.className=on?'on':'off';"
    "    const label=(n.relay_names&&n.relay_names[i])?n.relay_names[i]:`R${i+1}`;"
    "    b.textContent=label;"
    "    b.onclick=()=>toggle(n.node_id,i,on);"
    "    grid.appendChild(b);"
    "   }"
    "   sec.appendChild(grid); host.appendChild(sec);"
    "  });"
    " }catch(e){host.textContent='Error: '+e.message;}"
    " finally{_refreshBusy=false;}"
    "}"
    "setInterval(()=>refreshNodes(false),3000);"
    "window.addEventListener('load',()=>refreshNodes(true));"
    "</script></body></html>";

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

static void parse_peer_fields_from_json(cJSON *root, uint8_t exclude_node_id,
                                         peer_entry_t *out_peers, size_t *out_count)
{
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
        if (node_id == 0 || node_id > APP_MAX_NODES || node_id == exclude_node_id) {
            continue;
        }

        uint8_t mac[6] = {0};
        if (!parse_mac(peer_mac->valuestring, mac)) {
            continue;
        }

        out_peers[peer_count].node_id = node_id;
        memcpy(out_peers[peer_count].mac, mac, sizeof(mac));
        peer_count++;
    }

    *out_count = peer_count;
}

static esp_err_t save_runtime_settings_from_json(cJSON *root, bool *out_needs_reboot,
                                                  peer_entry_t *out_peers, size_t *out_peer_count)
{
    config_store_update_t update = {0};

    cJSON *item = cJSON_GetObjectItem(root, "node_id");
    if (cJSON_IsNumber(item)) {
        update.has_node_id = true;
        update.node_id = (uint8_t)item->valueint;
    }

    item = cJSON_GetObjectItem(root, "role");
    if (cJSON_IsNumber(item)) {
        update.has_role = true;
        update.role = (item->valueint == (int)ROLE_MASTER) ? ROLE_MASTER : ROLE_PEER;
    }

    item = cJSON_GetObjectItem(root, "wifi_ssid");
    if (cJSON_IsString(item)) {
        update.has_wifi_ssid = true;
        strncpy(update.wifi_ssid, item->valuestring, sizeof(update.wifi_ssid) - 1);
    }

    item = cJSON_GetObjectItem(root, "wifi_pass");
    if (cJSON_IsString(item)) {
        update.has_wifi_pass = true;
        strncpy(update.wifi_pass, item->valuestring, sizeof(update.wifi_pass) - 1);
    }

    item = cJSON_GetObjectItem(root, "api_token");
    if (cJSON_IsString(item)) {
        update.has_api_token = true;
        strncpy(update.api_token, item->valuestring, sizeof(update.api_token) - 1);
    }

    item = cJSON_GetObjectItem(root, "wifi_channel");
    if (cJSON_IsNumber(item)) {
        update.has_wifi_channel = true;
        update.wifi_channel = (uint8_t)item->valueint;
    }

    app_runtime_config_t current_cfg;
    config_store_load(&current_cfg);
    uint8_t target_node_id = update.has_node_id ? update.node_id : current_cfg.node_id;

    peer_entry_t peers[APP_MAX_PEERS] = {0};
    size_t peer_count = 0;
    parse_peer_fields_from_json(root, target_node_id, peers, &peer_count);

    bool needs_reboot = false;
    esp_err_t cfg_err = config_store_apply_update(&update, &needs_reboot);
    esp_err_t peer_err = config_store_save_peers(peers, peer_count);

    if (out_needs_reboot) {
        *out_needs_reboot = needs_reboot;
    }
    if (out_peers && out_peer_count) {
        memcpy(out_peers, peers, sizeof(peers));
        *out_peer_count = peer_count;
    }

    return (cfg_err == ESP_OK && peer_err == ESP_OK) ? ESP_OK : ESP_FAIL;
}

static esp_err_t handle_dashboard(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, DASHBOARD_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_settings_page(httpd_req_t *req)
{
    uint8_t local_node_id = espnow_get_local_node_id();
    uint8_t target_node_id = local_node_id;
    bool is_remote = false;

    char query[32] = {0};
    char node_str[8] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "node", node_str, sizeof(node_str)) == ESP_OK) {
        int parsed = atoi(node_str);
        if (parsed > 0 && parsed <= APP_MAX_NODES && (uint8_t)parsed != local_node_id) {
            target_node_id = (uint8_t)parsed;
            is_remote = true;
        }
    }

    app_node_role_t role;
    char wifi_ssid[33] = "";
    char wifi_pass[65] = "";
    char api_token[APP_TOKEN_MAX_LEN] = "";
    char peer1_node[8] = "";
    char peer1_mac[20] = "";
    char peer2_node[8] = "";
    char peer2_mac[20] = "";
    uint8_t node_id_value = target_node_id;

    app_runtime_config_t local_cfg;
    config_store_load(&local_cfg);
    uint8_t wifi_channel_value = local_cfg.wifi_channel;

    if (is_remote) {
        // The master has no visibility into a remote peer's current config,
        // so this is a blank "push new values" form, not a pre-filled edit.
        // Default the peer-pointer fields to this master's own node/MAC,
        // since that's almost always what a peer should point to.
        role = ROLE_PEER;
        uint8_t local_mac[6] = {0};
        if (esp_wifi_get_mac(WIFI_IF_STA, local_mac) == ESP_OK) {
            snprintf(peer1_node, sizeof(peer1_node), "%u", (unsigned)local_node_id);
            format_mac(local_mac, peer1_mac, sizeof(peer1_mac));
        }
    } else {
        node_id_value = local_cfg.node_id;
        role = local_cfg.role;
        strncpy(wifi_ssid, local_cfg.wifi_ssid, sizeof(wifi_ssid) - 1);
        strncpy(wifi_pass, local_cfg.wifi_pass, sizeof(wifi_pass) - 1);
        strncpy(api_token, local_cfg.api_token, sizeof(api_token) - 1);

        peer_entry_t peers[APP_MAX_PEERS] = {0};
        size_t peer_count = 0;
        config_store_load_peers(peers, 2, &peer_count);
        if (peer_count > 0) {
            snprintf(peer1_node, sizeof(peer1_node), "%u", (unsigned)peers[0].node_id);
            format_mac(peers[0].mac, peer1_mac, sizeof(peer1_mac));
        }
        if (peer_count > 1) {
            snprintf(peer2_node, sizeof(peer2_node), "%u", (unsigned)peers[1].node_id);
            format_mac(peers[1].mac, peer2_mac, sizeof(peer2_mac));
        }
    }

    char relay_names[APP_MAX_RELAYS][APP_RELAY_NAME_MAX_LEN];
    config_store_load_relay_names(target_node_id, relay_names);

    char button_rows[3072] = {0};
    size_t button_rows_off = 0;
    for (int i = 0; i < APP_MAX_RELAYS && button_rows_off < sizeof(button_rows); ++i) {
        int written = snprintf(button_rows + button_rows_off, sizeof(button_rows) - button_rows_off,
                                "<label for='btn_name_%d'>Button %d name:</label>"
                                "<input id='btn_name_%d' name='btn_name_%d' type='text' maxlength='%d' placeholder='R%d' value='%s'>",
                                i, i + 1, i, i, APP_RELAY_NAME_MAX_LEN - 1, i + 1, relay_names[i]);
        if (written > 0) {
            button_rows_off += (size_t)written;
        }
    }

    const size_t body_size = 6144 + sizeof(button_rows);
    char *body = (char *)calloc(1, body_size);
    if (!body) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    snprintf(body, body_size,
             "<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
             "<title>ESP32 Settings</title>"
             "<style>*{box-sizing:border-box}body{font-family:Arial,sans-serif;margin:20px;background:#f4f4f4}"
             ".card{background:#fff;padding:20px;border-radius:8px;box-shadow:0 2px 4px rgba(0,0,0,0.1);max-width:560px;margin:0 auto}"
             "form{display:flex;flex-direction:column}label{margin-top:10px;font-weight:bold}"
             "input,select{padding:10px;margin-top:5px;border-radius:4px;border:1px solid #ddd;width:100%%;font-size:16px}"
             "button{padding:12px;margin-top:20px;background:#007bff;color:#fff;border:none;cursor:pointer;border-radius:4px;font-size:16px;width:100%%}"
             "button:hover{background:#0056b3}.muted{font-size:0.9em;color:#666;margin:6px 0 0 0}"
             "@media (max-width:480px){body{margin:10px}.card{padding:14px}}"
             "</style></head><body>"
             "<div class='card'><h1>%s</h1><p class='muted'>%s</p>"
             "<p class='muted'><a href='/'>← Back to dashboard</a></p>"
             "<form id='settings-form'>"
             "<label for='node_id'>Node ID (1-3):</label><input id='node_id' name='node_id' type='number' min='1' max='3' value='%u'>"
             "<label for='role'>Role:</label><select id='role' name='role'>"
             "<option value='0' %s>Peer</option><option value='1' %s>Master</option></select>"
             "<label for='wifi_channel'>Wi-Fi Channel (1-13):</label><input id='wifi_channel' name='wifi_channel' type='number' min='1' max='13' value='%u'>"
             "<p class='muted'>Must match the router's fixed channel — required for ESP-NOW to reach the master.</p>"
             "<div id='wifi-fields'>"
             "<label for='wifi_ssid'>WiFi SSID:</label><input id='wifi_ssid' name='wifi_ssid' type='text' value='%s'>"
             "<label for='wifi_pass'>WiFi Password:</label><input id='wifi_pass' name='wifi_pass' type='password' value='%s'>"
             "</div>"
             "<label for='api_token' id='api-token-label'>API Token:</label><input id='api_token' name='api_token' type='text' value='%s'>"
             "<p id='api-token-hint' class='muted'></p>"
             "<div style='margin-top:16px;border-top:1px solid #eee;padding-top:12px'><h3 id='peer-title'>Peer Configuration</h3>"
             "<label for='peer1_node' id='peer1-node-label'>Peer 1 Node ID:</label><input id='peer1_node' name='peer1_node' type='number' min='1' max='3' value='%s'>"
             "<label for='peer1_mac' id='peer1-mac-label'>Peer 1 MAC:</label><input id='peer1_mac' name='peer1_mac' type='text' placeholder='AA:BB:CC:DD:EE:FF' value='%s'>"
             "<div id='peer2-fields'>"
             "<label for='peer2_node'>Peer 2 Node ID:</label><input id='peer2_node' name='peer2_node' type='number' min='1' max='3' value='%s'>"
             "<label for='peer2_mac'>Peer 2 MAC:</label><input id='peer2_mac' name='peer2_mac' type='text' placeholder='AA:BB:CC:DD:EE:FF' value='%s'>"
             "</div></div>"
             "<button type='submit'>%s</button></form></div>"
             "<div class='card' style='margin-top:16px'><h1>Button Names</h1>"
             "<p class='muted'>Custom labels shown on the dashboard for this node's relay buttons. Leave blank to show the default R# label. Saved instantly, no reboot needed.</p>"
             "<form id='button-names-form'>%s"
             "<button type='submit'>Save Button Names</button></form></div>"
             "<script>"
             "const IS_REMOTE=%s;"
             "const TARGET_NODE=%u;"
             "function updateRoleFields(){"
             " const isMaster=document.getElementById('role').value==='1';"
             " document.getElementById('wifi-fields').style.display=isMaster?'':'none';"
             " document.getElementById('peer2-fields').style.display=isMaster?'':'none';"
             " document.getElementById('peer-title').textContent=isMaster?'Peer Configuration':'Master Configuration';"
             " document.getElementById('peer1-node-label').textContent=isMaster?'Peer 1 Node ID:':'Master Node ID:';"
             " document.getElementById('peer1-mac-label').textContent=isMaster?'Peer 1 MAC:':'Master MAC Address:';"
             " document.getElementById('api-token-hint').textContent=IS_REMOTE?'Required — must match the peer\\'s current API Token (or its current token if still unset).':'Leave blank to allow open API access (no token required).';"
             "}"
             "document.getElementById('role').addEventListener('change', updateRoleFields);"
             "updateRoleFields();"
             "document.getElementById('settings-form').addEventListener('submit', function(e){e.preventDefault();"
             "const isMaster=document.getElementById('role').value==='1';"
             "const payload={node_id:Number(document.getElementById('node_id').value),role:Number(document.getElementById('role').value),"
             "wifi_channel:Number(document.getElementById('wifi_channel').value),"
             "api_token:document.getElementById('api_token').value,"
             "peer1_node:Number(document.getElementById('peer1_node').value||0),peer1_mac:document.getElementById('peer1_mac').value};"
             "if(isMaster){"
             " payload.wifi_ssid=document.getElementById('wifi_ssid').value;"
             " payload.wifi_pass=document.getElementById('wifi_pass').value;"
             " payload.peer2_node=Number(document.getElementById('peer2_node').value||0);"
             " payload.peer2_mac=document.getElementById('peer2_mac').value;"
             "}"
             "let url='/api/v1/settings';"
             "if(IS_REMOTE){"
             " url='/api/v1/peer_config';"
             " payload.target_node=TARGET_NODE;"
             " if(!payload.api_token){alert('API Token is required to push settings to a peer.');return;}"
             "}"
             "fetch(url,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)})"
             ".then(async r=>{if(!r.ok){alert('Failed to save settings.');return;}"
             " if(IS_REMOTE){alert('Settings sent to the peer. Check its serial log to confirm it applied.');return;}"
             " const data=await r.json();"
             " alert(data.reboot?'Settings saved. The device will reboot.':'Settings saved.');});"
             "});"
             "document.getElementById('button-names-form').addEventListener('submit', function(e){e.preventDefault();"
             "const names=[];"
             "for(let i=0;i<%d;i++){names.push(document.getElementById('btn_name_'+i).value);}"
             "fetch('/api/v1/button_names',{method:'POST',headers:{'Content-Type':'application/json'},"
             "body:JSON.stringify({node_id:TARGET_NODE,names:names})})"
             ".then(r=>{if(!r.ok){alert('Failed to save button names.');return;} alert('Button names saved.');});"
             "});"
             "</script></body></html>",
             is_remote ? "Push Settings to Peer" : "Device Settings",
             is_remote ? "Send new configuration to this peer over ESP-NOW. Fields are blank because the master can't see a peer's current values."
                       : "Update the saved configuration and reboot the device.",
             node_id_value,
             (role == ROLE_MASTER) ? "selected" : "",
             (role == ROLE_MASTER) ? "" : "selected",
             (unsigned)wifi_channel_value,
             wifi_ssid,
             wifi_pass,
             api_token,
             peer1_node,
             peer1_mac,
             peer2_node,
             peer2_mac,
             is_remote ? "Send to Peer" : "Save & Reboot",
             button_rows,
             is_remote ? "true" : "false",
             (unsigned)target_node_id,
             APP_MAX_RELAYS);

    httpd_resp_set_type(req, "text/html");
    esp_err_t err = httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
    free(body);
    return err;
}

static esp_err_t handle_settings_submit(httpd_req_t *req)
{
    int content_len = req->content_len;
    if (content_len <= 0 || content_len > 4096) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid payload size");
    }

    char *buf = (char *)calloc(1, (size_t)content_len + 1);
    if (!buf) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }

    int total = 0;
    int remaining = content_len;
    while (remaining > 0) {
        int read_len = httpd_req_recv(req, buf + total, remaining);
        if (read_len <= 0) {
            free(buf);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "payload read failed");
        }
        total += read_len;
        remaining -= read_len;
    }
    buf[total] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    }

    bool needs_reboot = false;
    peer_entry_t peers[APP_MAX_PEERS] = {0};
    size_t peer_count = 0;
    esp_err_t save_err = save_runtime_settings_from_json(root, &needs_reboot, peers, &peer_count);
    cJSON_Delete(root);
    if (save_err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save settings");
    }

    if (!needs_reboot) {
        // Wi-Fi credentials/role/node_id are unchanged, so apply peers and
        // token in place instead of restarting and dropping the STA link.
        for (size_t i = 0; i < peer_count; ++i) {
            esp_err_t peer_err = espnow_add_peer(peers[i].mac, peers[i].node_id);
            if (peer_err != ESP_OK) {
                ESP_LOGW(TAG, "live peer update failed node=%u err=0x%x", peers[i].node_id, (unsigned)peer_err);
            }
        }
        ESP_LOGI(TAG, "Settings saved without reboot (Wi-Fi/role/node_id unchanged)");
    }

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    cJSON_AddStringToObject(resp, "status", "saved");
    cJSON_AddBoolToObject(resp, "reboot", needs_reboot);
    esp_err_t err = send_json(req, resp);
    cJSON_Delete(resp);
    if (err != ESP_OK) {
        return err;
    }

    if (needs_reboot) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }
    return ESP_OK;
}

static esp_err_t handle_button_names_submit(httpd_req_t *req)
{
    int content_len = req->content_len;
    if (content_len <= 0 || content_len > 4096) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid payload size");
    }

    char *buf = (char *)calloc(1, (size_t)content_len + 1);
    if (!buf) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }

    int total = 0;
    int remaining = content_len;
    while (remaining > 0) {
        int read_len = httpd_req_recv(req, buf + total, remaining);
        if (read_len <= 0) {
            free(buf);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "payload read failed");
        }
        total += read_len;
        remaining -= read_len;
    }
    buf[total] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    }

    cJSON *node_id_json = cJSON_GetObjectItem(root, "node_id");
    cJSON *names_json = cJSON_GetObjectItem(root, "names");
    if (!cJSON_IsNumber(node_id_json) || !cJSON_IsArray(names_json)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "node_id and names are required");
    }

    uint8_t node_id = (uint8_t)node_id_json->valueint;
    if (node_id == 0 || node_id > APP_MAX_NODES) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid node_id");
    }

    char names[APP_MAX_RELAYS][APP_RELAY_NAME_MAX_LEN] = {0};
    int idx = 0;
    cJSON *name_item = NULL;
    cJSON_ArrayForEach(name_item, names_json)
    {
        if (idx >= APP_MAX_RELAYS) {
            break;
        }
        if (cJSON_IsString(name_item)) {
            strncpy(names[idx], name_item->valuestring, sizeof(names[idx]) - 1);
        }
        idx++;
    }
    cJSON_Delete(root);

    esp_err_t save_err = config_store_save_relay_names(node_id, names);
    if (save_err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save button names");
    }

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    cJSON_AddStringToObject(resp, "status", "saved");
    esp_err_t err = send_json(req, resp);
    cJSON_Delete(resp);
    return err;
}

static esp_err_t handle_peer_config_submit(httpd_req_t *req)
{
    if (!http_auth_check(req)) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "unauthorized");
    }

    int content_len = req->content_len;
    if (content_len <= 0 || content_len > 4096) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid payload size");
    }

    char *buf = (char *)calloc(1, (size_t)content_len + 1);
    if (!buf) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }

    int total = 0;
    int remaining = content_len;
    while (remaining > 0) {
        int read_len = httpd_req_recv(req, buf + total, remaining);
        if (read_len <= 0) {
            free(buf);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "payload read failed");
        }
        total += read_len;
        remaining -= read_len;
    }
    buf[total] = '\0';

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    }

    cJSON *target_node_json = cJSON_GetObjectItem(root, "target_node");
    cJSON *api_token_json = cJSON_GetObjectItem(root, "api_token");
    if (!cJSON_IsNumber(target_node_json) || !cJSON_IsString(api_token_json) ||
        api_token_json->valuestring[0] == '\0') {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "target_node and api_token are required");
    }

    uint8_t target_node = (uint8_t)target_node_json->valueint;
    uint8_t target_mac[6] = {0};
    if (!espnow_find_peer_mac(target_node, target_mac)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "peer not found");
    }

    protocol_config_frame_t frame = {
        .magic = PROTOCOL_MAGIC,
        .version = PROTOCOL_VERSION,
        .cmd_type = CMD_SET_CONFIG,
        .source_node = espnow_get_local_node_id(),
        .target_node = target_node,
        .command_id = (uint16_t)(esp_random() & 0xFFFF),
    };
    strncpy(frame.api_token, api_token_json->valuestring, sizeof(frame.api_token) - 1);

    cJSON *item = cJSON_GetObjectItem(root, "node_id");
    if (cJSON_IsNumber(item)) {
        frame.fields_present |= PROTOCOL_CONFIG_FIELD_NODE_ID;
        frame.new_node_id = (uint8_t)item->valueint;
    }

    item = cJSON_GetObjectItem(root, "role");
    if (cJSON_IsNumber(item)) {
        frame.fields_present |= PROTOCOL_CONFIG_FIELD_ROLE;
        frame.new_role = (item->valueint == (int)ROLE_MASTER) ? (uint8_t)ROLE_MASTER : (uint8_t)ROLE_PEER;
    }

    item = cJSON_GetObjectItem(root, "wifi_ssid");
    if (cJSON_IsString(item)) {
        frame.fields_present |= PROTOCOL_CONFIG_FIELD_WIFI_SSID;
        strncpy(frame.wifi_ssid, item->valuestring, sizeof(frame.wifi_ssid) - 1);
    }

    item = cJSON_GetObjectItem(root, "wifi_pass");
    if (cJSON_IsString(item)) {
        frame.fields_present |= PROTOCOL_CONFIG_FIELD_WIFI_PASS;
        strncpy(frame.wifi_pass, item->valuestring, sizeof(frame.wifi_pass) - 1);
    }

    item = cJSON_GetObjectItem(root, "wifi_channel");
    if (cJSON_IsNumber(item)) {
        frame.fields_present |= PROTOCOL_CONFIG_FIELD_WIFI_CHANNEL;
        frame.new_wifi_channel = (uint8_t)item->valueint;
    }

    peer_entry_t peers[APP_MAX_PEERS] = {0};
    size_t peer_count = 0;
    uint8_t exclude_node_id = (frame.fields_present & PROTOCOL_CONFIG_FIELD_NODE_ID) ? frame.new_node_id : target_node;
    parse_peer_fields_from_json(root, exclude_node_id, peers, &peer_count);
    cJSON_Delete(root);

    if (peer_count > 0) {
        frame.fields_present |= PROTOCOL_CONFIG_FIELD_PEERS;
        frame.peer_count = (uint8_t)peer_count;
        for (size_t i = 0; i < peer_count && i < 2; ++i) {
            frame.peer_node[i] = peers[i].node_id;
            memcpy(frame.peer_mac[i], peers[i].mac, 6);
        }
    }

    esp_err_t send_err = espnow_send_config_cmd(target_mac, &frame);
    if (send_err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to send config to peer");
    }

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
    }
    cJSON_AddStringToObject(resp, "status", "sent");
    esp_err_t err = send_json(req, resp);
    cJSON_Delete(resp);
    return err;
}

static bool http_auth_check(httpd_req_t *req)
{
    const char *token = config_store_get_api_token();
    // Empty token or the default placeholder token means auth is disabled for local setup flows.
    if (!token || token[0] == '\0' || strcmp(token, APP_DEFAULT_API_TOKEN) == 0) {
        return true;
    }

    char auth_header[128] = {0};
    size_t header_len = httpd_req_get_hdr_value_len(req, "X-API-Token");
    if (header_len == 0 || header_len >= sizeof(auth_header)) {
        return false;
    }

    if (httpd_req_get_hdr_value_str(req, "X-API-Token", auth_header, sizeof(auth_header)) != ESP_OK) {
        return false;
    }

    return strcmp(auth_header, token) == 0;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *out = cJSON_PrintUnformatted(root);
    if (!out) {
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, out);
    cJSON_free(out);
    return err;
}

static esp_err_t handle_health(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "status", "ok");
    cJSON_AddNumberToObject(root, "local_relays", state_manager_get_local_relays());
    esp_err_t err = send_json(req, root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t handle_get_nodes(httpd_req_t *req)
{
    if (!http_auth_check(req)) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "unauthorized");
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *nodes = cJSON_AddArrayToObject(root, "nodes");

    for (uint8_t id = 1; id <= APP_MAX_NODES; ++id) {
        uint16_t mask = 0;
        uint32_t last_seen = 0;
        state_manager_get_node_snapshot(id, &mask, &last_seen);

        char mac_str[20] = "UNKNOWN";
        uint8_t local_node_id = espnow_get_local_node_id();
        if (id == local_node_id) {
            uint8_t local_mac[6] = {0};
            if (esp_wifi_get_mac(WIFI_IF_STA, local_mac) == ESP_OK) {
                format_mac(local_mac, mac_str, sizeof(mac_str));
            } else {
                strncpy(mac_str, "LOCAL", sizeof(mac_str) - 1);
                mac_str[sizeof(mac_str) - 1] = '\0';
            }
        } else {
            uint8_t peer_mac[6] = {0};
            if (espnow_find_peer_mac(id, peer_mac)) {
                format_mac(peer_mac, mac_str, sizeof(mac_str));
            }
        }

        char relay_names[APP_MAX_RELAYS][APP_RELAY_NAME_MAX_LEN];
        config_store_load_relay_names(id, relay_names);

        cJSON *n = cJSON_CreateObject();
        cJSON_AddNumberToObject(n, "node_id", id);
        cJSON_AddNumberToObject(n, "relay_mask", mask);
        cJSON_AddNumberToObject(n, "last_seen_ms", last_seen);
        cJSON_AddStringToObject(n, "mac", mac_str);
        cJSON_AddBoolToObject(n, "is_local", id == local_node_id);
        cJSON *names_arr = cJSON_AddArrayToObject(n, "relay_names");
        for (int i = 0; i < APP_MAX_RELAYS; ++i) {
            cJSON_AddItemToArray(names_arr, cJSON_CreateString(relay_names[i]));
        }
        cJSON_AddItemToArray(nodes, n);
    }

    esp_err_t err = send_json(req, root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t handle_set_relay(httpd_req_t *req)
{
    if (!http_auth_check(req)) {
        return httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "unauthorized");
    }

    int content_len = req->content_len;
    if (content_len <= 0 || content_len > 256) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid payload size");
    }

    char body[257] = {0};
    int read_len = httpd_req_recv(req, body, content_len);
    if (read_len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "payload read failed");
    }
    body[read_len] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    }

    cJSON *node_id_json = cJSON_GetObjectItem(root, "node_id");
    cJSON *relay_index_json = cJSON_GetObjectItem(root, "relay_index");
    cJSON *value_json = cJSON_GetObjectItem(root, "value");

    if (!cJSON_IsNumber(node_id_json) || !cJSON_IsNumber(relay_index_json) || !cJSON_IsNumber(value_json)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing required fields");
    }

    uint8_t node_id = (uint8_t)node_id_json->valueint;
    uint8_t relay_index = (uint8_t)relay_index_json->valueint;
    uint8_t value = (uint8_t)value_json->valueint;

    uint8_t target_mac[6] = {0};
    bool has_peer_mac = espnow_find_peer_mac(node_id, target_mac);
    uint8_t local_node_id = espnow_get_local_node_id();
    if (has_peer_mac) {
        ESP_LOGI(TAG,
                 "Dashboard toggle request: node=%u MAC=%02X:%02X:%02X:%02X:%02X:%02X relay=%u value=%u",
                 node_id,
                 target_mac[0], target_mac[1], target_mac[2],
                 target_mac[3], target_mac[4], target_mac[5],
                 relay_index, value);
    } else if (node_id == local_node_id) {
        ESP_LOGI(TAG,
                 "Dashboard toggle request: node=%u MAC=LOCAL relay=%u value=%u",
                 node_id, relay_index, value);
    } else {
        ESP_LOGW(TAG,
                 "Dashboard toggle request: node=%u MAC=UNKNOWN relay=%u value=%u",
                 node_id, relay_index, value);
    }

    uint16_t command_id = 0;
    esp_err_t apply_err = state_manager_apply_remote_set(node_id, relay_index, value, &command_id);

    cJSON_Delete(root);

    if (apply_err != ESP_OK) {
        ESP_LOGW(TAG, "apply remote set failed err=0x%x", (unsigned)apply_err);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "relay set failed");
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "status", "accepted");
    cJSON_AddNumberToObject(resp, "command_id", command_id);
    esp_err_t err = send_json(req, resp);
    cJSON_Delete(resp);
    return err;
}

esp_err_t http_server_start(void)
{
    if (s_server) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 11;
    config.stack_size = 8192;

    ESP_RETURN_ON_ERROR(httpd_start(&s_server, &config), TAG, "httpd_start failed");

    httpd_uri_t health_uri = {
        .uri = "/api/v1/health",
        .method = HTTP_GET,
        .handler = handle_health,
        .user_ctx = NULL,
    };

    httpd_uri_t dashboard_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = handle_dashboard,
        .user_ctx = NULL,
    };

    httpd_uri_t nodes_uri = {
        .uri = "/api/v1/nodes",
        .method = HTTP_GET,
        .handler = handle_get_nodes,
        .user_ctx = NULL,
    };

    httpd_uri_t set_relay_uri = {
        .uri = "/api/v1/relays",
        .method = HTTP_POST,
        .handler = handle_set_relay,
        .user_ctx = NULL,
    };

    httpd_uri_t settings_page_uri = {
        .uri = "/settings",
        .method = HTTP_GET,
        .handler = handle_settings_page,
        .user_ctx = NULL,
    };

    httpd_uri_t settings_submit_uri = {
        .uri = "/api/v1/settings",
        .method = HTTP_POST,
        .handler = handle_settings_submit,
        .user_ctx = NULL,
    };

    httpd_uri_t peer_config_uri = {
        .uri = "/api/v1/peer_config",
        .method = HTTP_POST,
        .handler = handle_peer_config_submit,
        .user_ctx = NULL,
    };

    httpd_uri_t button_names_uri = {
        .uri = "/api/v1/button_names",
        .method = HTTP_POST,
        .handler = handle_button_names_submit,
        .user_ctx = NULL,
    };

    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &dashboard_uri), TAG, "register dashboard uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &health_uri), TAG, "register health uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &nodes_uri), TAG, "register nodes uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &set_relay_uri), TAG, "register relays uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &settings_page_uri), TAG, "register settings page uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &settings_submit_uri), TAG, "register settings submit uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &peer_config_uri), TAG, "register peer config uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &button_names_uri), TAG, "register button names uri failed");

    ESP_LOGI(TAG, "HTTP server started");
    return ESP_OK;
}

void http_server_stop(void)
{
    if (!s_server) {
        return;
    }

    httpd_stop(s_server);
    s_server = NULL;
}
