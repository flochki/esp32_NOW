#include "http_server.h"

#include <string.h>

#include "cJSON.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_wifi.h"

#include "app_config.h"
#include "config_store.h"
#include "espnow_link.h"
#include "state_manager.h"

static const char *TAG = "http_server";
static httpd_handle_t s_server;

static void format_mac(const uint8_t mac[6], char *out, size_t out_len)
{
    snprintf(out, out_len, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static const char DASHBOARD_HTML[] =
    "<!doctype html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>ESP32 Relay Dashboard</title>"
    "<style>body{font-family:Arial,sans-serif;margin:16px}"
    ".row{display:flex;gap:8px;align-items:center;margin:8px 0}"
    ".grid{display:grid;grid-template-columns:repeat(4,minmax(140px,1fr));gap:8px}"
    "button{padding:8px;border:1px solid #ccc;border-radius:6px;background:#f5f5f5;cursor:pointer}"
    "button.on{background:#c8f7c5} button.off{background:#ffd1d1}"
    "h2{margin-top:20px} .muted{color:#666;font-size:12px}</style></head><body>"
    "<h1>ESP32-S3 Relays</h1>"
    "<div class='row'><label>API Token</label><input id='token' type='password' style='min-width:260px'>"
    "<button onclick='refreshNodes()'>Refresh</button></div>"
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
    "   sec.innerHTML=`<h2>Node ${n.node_id}</h2><div class='muted'>MAC: ${n.mac}</div><div class='muted'>Last seen: ${n.last_seen_ms} ms</div>`;"
    "   const grid=document.createElement('div'); grid.className='grid';"
    "   for(let i=0;i<16;i++){"
    "    const on=relayOn(n.relay_mask,i);"
    "    const b=document.createElement('button');"
    "    b.className=on?'on':'off';"
    "    b.textContent=`R${i+1}: ${on?'ON':'OFF'}`;"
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

static esp_err_t handle_dashboard(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, DASHBOARD_HTML, HTTPD_RESP_USE_STRLEN);
}

static bool http_auth_check(httpd_req_t *req)
{
    const char *token = config_store_get_api_token();
    // Empty token means auth is disabled (open access).
    if (!token || token[0] == '\0') {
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

        cJSON *n = cJSON_CreateObject();
        cJSON_AddNumberToObject(n, "node_id", id);
        cJSON_AddNumberToObject(n, "relay_mask", mask);
        cJSON_AddNumberToObject(n, "last_seen_ms", last_seen);
        cJSON_AddStringToObject(n, "mac", mac_str);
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
    config.max_uri_handlers = 8;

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

    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &dashboard_uri), TAG, "register dashboard uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &health_uri), TAG, "register health uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &nodes_uri), TAG, "register nodes uri failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_server, &set_relay_uri), TAG, "register relays uri failed");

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
