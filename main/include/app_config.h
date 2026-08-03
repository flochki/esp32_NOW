#pragma once

#include <stdbool.h>
#include <stdint.h>

#define APP_MAX_NODES 3
#define APP_MAX_RELAYS 16
#define APP_MAX_TOUCH_PADS 16
#define APP_MAX_PEERS 8
#define APP_TOKEN_MAX_LEN 64
#define APP_RELAY_NAME_MAX_LEN 20

// Most 16-channel relay modules are active-low (IN=0 turns relay ON).
#define APP_RELAY_ACTIVE_LOW 1

// Onboard WS2812 RGB LED data GPIO (GPIO48 on most ESP32-S3 devkits).
#define APP_ONBOARD_LED_GPIO 48


#define APP_DEFAULT_WIFI_SSID "CHANGE_ME"
#define APP_DEFAULT_WIFI_PASS "CHANGE_ME"
#define APP_DEFAULT_API_TOKEN "CHANGE_ME_STRONG_TOKEN"

#define APP_TOUCH_SCL_GPIO 2
#define APP_TOUCH_SDO_GPIO 1
#define APP_TOUCH_ACTIVE_LOW 1


#define APP_FACTORY_RESET_GPIO 14

// Set to 1 to enable boot-time factory reset pin check.
// Keep disabled if reset pin is not wired with a stable pull-up/button.
#define APP_FACTORY_RESET_ENABLED 1

#define APP_FACTORY_RESET_HOLD_MS 3000

// Double-reset detection (onboard EN/RESET button):
// press reset twice within this window to erase app config.
#define APP_DOUBLE_RESET_ENABLED 0
#define APP_DOUBLE_RESET_WINDOW_MS 8000

typedef enum {
    ROLE_PEER = 0,
    ROLE_MASTER = 1,
} app_node_role_t;

typedef struct {
    uint8_t node_id;
    app_node_role_t role;
    char wifi_ssid[33];
    char wifi_pass[65];
    char api_token[APP_TOKEN_MAX_LEN];
    // Fixed 2.4GHz channel (1-13) the router is locked to. The master's
    // radio follows the AP's real channel automatically on connect; peers
    // never associate to an AP, so they need this to know which channel to
    // sit on for ESP-NOW to reach the master at all.
    uint8_t wifi_channel;
    bool provisioned;
} app_runtime_config_t;
