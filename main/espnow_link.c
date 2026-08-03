#include "espnow_link.h"

#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_wifi.h"

#include "app_config.h"

static const char *TAG = "espnow_link";

static const char *cmd_type_to_str(uint8_t cmd_type)
{
    switch (cmd_type) {
        case CMD_SET_RELAY:    return "SET_RELAY";
        case CMD_SET_ALL:      return "SET_ALL";
        case CMD_STATE_SYNC:   return "STATE_SYNC";
        case CMD_TOUCH_EVENT:  return "TOUCH_EVENT";
        case CMD_ACK:          return "ACK";
        case CMD_HEARTBEAT:    return "HEARTBEAT";
        case CMD_SET_CONFIG:   return "SET_CONFIG";
        default:               return "UNKNOWN";
    }
}

static peer_entry_t s_peers[APP_MAX_PEERS];
static size_t s_peer_count;
static uint8_t s_local_node_id;
static espnow_rx_handler_t s_on_rx;
static espnow_config_rx_handler_t s_on_config_rx;

static void espnow_recv_cb(const esp_now_recv_info_t *recv_info, const uint8_t *data, int len)
{
    if (!recv_info || !data || len <= 0) {
        return;
    }

    if (s_on_config_rx && (size_t)len == sizeof(protocol_config_frame_t)) {
        protocol_config_frame_t config_frame;
        if (protocol_decode_config_cmd(data, (size_t)len, &config_frame) &&
            config_frame.cmd_type == CMD_SET_CONFIG) {
            ESP_LOGI(TAG, "RX: config push from MAC=%02X:%02X:%02X:%02X:%02X:%02X src_node=%u tgt_node=%u cmd_id=%u",
                     recv_info->src_addr[0], recv_info->src_addr[1], recv_info->src_addr[2],
                     recv_info->src_addr[3], recv_info->src_addr[4], recv_info->src_addr[5],
                     config_frame.source_node, config_frame.target_node, config_frame.command_id);
            s_on_config_rx(recv_info->src_addr, &config_frame);
            return;
        }
    }

    if (!s_on_rx) {
        return;
    }

    protocol_frame_t frame;
    if (!protocol_decode_cmd(data, (size_t)len, &frame)) {
        return;
    }

    ESP_LOGI(TAG, "RX: from MAC=%02X:%02X:%02X:%02X:%02X:%02X node=%u cmd=%s src_node=%u tgt_node=%u relay_idx=%u cmd_id=%u",
             recv_info->src_addr[0], recv_info->src_addr[1], recv_info->src_addr[2],
             recv_info->src_addr[3], recv_info->src_addr[4], recv_info->src_addr[5],
             frame.source_node, cmd_type_to_str(frame.cmd_type),
             frame.source_node, frame.target_node, frame.relay_index, frame.command_id);

    s_on_rx(recv_info->src_addr, &frame);
}

esp_err_t espnow_link_init(uint8_t local_node_id, espnow_rx_handler_t on_rx)
{
    s_local_node_id = local_node_id;
    s_on_rx = on_rx;
    s_peer_count = 0;

    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "esp_now_init failed");
    ESP_RETURN_ON_ERROR(esp_now_register_recv_cb(espnow_recv_cb), TAG, "register recv cb failed");

    ESP_LOGI(TAG, "ESP-NOW initialized, node=%u", local_node_id);
    return ESP_OK;
}

void espnow_link_set_config_handler(espnow_config_rx_handler_t handler)
{
    s_on_config_rx = handler;
}

esp_err_t espnow_add_peer(const uint8_t mac[6], uint8_t node_id)
{
    if (!mac) {
        return ESP_ERR_INVALID_ARG;
    }

    // Update in place if this node_id is already known, so settings can be
    // re-applied live (without a reboot) without growing s_peers unbounded.
    for (size_t i = 0; i < s_peer_count; ++i) {
        if (s_peers[i].node_id != node_id) {
            continue;
        }

        if (memcmp(s_peers[i].mac, mac, 6) == 0) {
            return ESP_OK;
        }

        if (esp_now_is_peer_exist(s_peers[i].mac)) {
            esp_now_del_peer(s_peers[i].mac);
        }

        esp_now_peer_info_t peer = {0};
        memcpy(peer.peer_addr, mac, 6);
        peer.channel = 0;
        peer.ifidx = WIFI_IF_STA;
        peer.encrypt = false;

        if (!esp_now_is_peer_exist(mac)) {
            ESP_RETURN_ON_ERROR(esp_now_add_peer(&peer), TAG, "add peer failed");
        }

        memcpy(s_peers[i].mac, mac, 6);
        ESP_LOGI(TAG, "Peer updated: node=%u MAC=%02X:%02X:%02X:%02X:%02X:%02X",
                 node_id, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return ESP_OK;
    }

    if (s_peer_count >= APP_MAX_PEERS) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_now_peer_info_t peer = {0};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;

    if (!esp_now_is_peer_exist(mac)) {
        ESP_RETURN_ON_ERROR(esp_now_add_peer(&peer), TAG, "add peer failed");
    }

    memcpy(s_peers[s_peer_count].mac, mac, 6);
    s_peers[s_peer_count].node_id = node_id;
    s_peer_count++;
    ESP_LOGI(TAG, "Peer added: node=%u MAC=%02X:%02X:%02X:%02X:%02X:%02X",
             node_id, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    return ESP_OK;
}

esp_err_t espnow_send_cmd(const uint8_t mac[6], const protocol_frame_t *frame)
{
    if (!mac || !frame) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t payload[sizeof(protocol_frame_t)] = {0};
    size_t payload_len = protocol_encode_cmd(frame, payload, sizeof(payload));
    if (payload_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = esp_now_send(mac, payload, payload_len);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "TX: to MAC=%02X:%02X:%02X:%02X:%02X:%02X cmd=%s src_node=%u tgt_node=%u relay_idx=%u cmd_id=%u",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 cmd_type_to_str(frame->cmd_type), frame->source_node,
                 frame->target_node, frame->relay_index, frame->command_id);
    } else {
        ESP_LOGW(TAG, "TX fail to MAC=%02X:%02X:%02X:%02X:%02X:%02X cmd=%s err=0x%x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 cmd_type_to_str(frame->cmd_type), (unsigned)err);
    }

    return err;
}

esp_err_t espnow_send_config_cmd(const uint8_t mac[6], const protocol_config_frame_t *frame)
{
    if (!mac || !frame) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t payload[sizeof(protocol_config_frame_t)] = {0};
    size_t payload_len = protocol_encode_config_cmd(frame, payload, sizeof(payload));
    if (payload_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = esp_now_send(mac, payload, payload_len);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "TX: config push to MAC=%02X:%02X:%02X:%02X:%02X:%02X src_node=%u tgt_node=%u cmd_id=%u",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 frame->source_node, frame->target_node, frame->command_id);
    } else {
        ESP_LOGW(TAG, "TX config push fail to MAC=%02X:%02X:%02X:%02X:%02X:%02X err=0x%x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], (unsigned)err);
    }

    return err;
}

esp_err_t espnow_broadcast_cmd(const protocol_frame_t *frame)
{
    if (!frame) {
        return ESP_ERR_INVALID_ARG;
    }

    for (size_t i = 0; i < s_peer_count; ++i) {
        esp_err_t err = espnow_send_cmd(s_peers[i].mac, frame);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "broadcast send failed idx=%u err=0x%x", (unsigned)i, (unsigned)err);
        }
    }

    return ESP_OK;
}

bool espnow_find_peer_mac(uint8_t node_id, uint8_t out_mac[6])
{
    if (!out_mac) {
        return false;
    }

    for (size_t i = 0; i < s_peer_count; ++i) {
        if (s_peers[i].node_id == node_id) {
            memcpy(out_mac, s_peers[i].mac, 6);
            return true;
        }
    }

    return false;
}

uint8_t espnow_get_local_node_id(void)
{
    return s_local_node_id;
}

void espnow_retry_unacked(void)
{
}
