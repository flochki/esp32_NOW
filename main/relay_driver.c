#include "relay_driver.h"

#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "app_config.h"

static const char *TAG = "relay_driver";

static uint16_t s_relay_mask;

static inline int relay_level_for_state(bool on)
{
#if APP_RELAY_ACTIVE_LOW
    return on ? 0 : 1;
#else
    return on ? 1 : 0;
#endif
}

static const gpio_num_t relay_gpio_map[APP_MAX_RELAYS] = {
    GPIO_NUM_4, GPIO_NUM_5, GPIO_NUM_6, GPIO_NUM_7,
    GPIO_NUM_15, GPIO_NUM_16, GPIO_NUM_17, GPIO_NUM_20,
    GPIO_NUM_8, GPIO_NUM_9, GPIO_NUM_10, GPIO_NUM_19,
    GPIO_NUM_12, GPIO_NUM_13, GPIO_NUM_3, GPIO_NUM_21,
};

esp_err_t relay_driver_init(void)
{
    s_relay_mask = 0;
    for (int i = 0; i < APP_MAX_RELAYS; ++i) {
        gpio_num_t pin = relay_gpio_map[i];
        // Preload OFF level before switching pin to output to minimize power-up glitches.
        ESP_RETURN_ON_ERROR(gpio_reset_pin(pin), TAG, "gpio_reset_pin failed");
        ESP_RETURN_ON_ERROR(gpio_set_level(pin, relay_level_for_state(false)), TAG, "gpio_set_level preload failed");
        ESP_RETURN_ON_ERROR(gpio_set_direction(pin, GPIO_MODE_OUTPUT), TAG, "gpio_set_direction failed");
        ESP_RETURN_ON_ERROR(gpio_set_pull_mode(pin, GPIO_FLOATING), TAG, "gpio_set_pull_mode failed");
    }

    ESP_LOGI(TAG, "relay driver initialized (active_%s)",
#if APP_RELAY_ACTIVE_LOW
             "low"
#else
             "high"
#endif
    );
    return ESP_OK;
}

esp_err_t relay_set(uint8_t relay_index, bool on)
{
    if (relay_index >= APP_MAX_RELAYS) {
        return ESP_ERR_INVALID_ARG;
    }

    int level = relay_level_for_state(on);
    ESP_RETURN_ON_ERROR(gpio_set_level(relay_gpio_map[relay_index], level), TAG, "relay set failed");

    if (on) {
        s_relay_mask |= (1U << relay_index);
    } else {
        s_relay_mask &= ~(1U << relay_index);
    }

    ESP_LOGI(TAG, "relay[%u] logical=%u gpio=%d level=%d mask=0x%04X",
             (unsigned)relay_index,
             on ? 1U : 0U,
             (int)relay_gpio_map[relay_index],
             level,
             s_relay_mask);

    return ESP_OK;
}

uint16_t relay_get_all(void)
{
    return s_relay_mask;
}

esp_err_t relay_set_all(uint16_t mask)
{
    for (uint8_t i = 0; i < APP_MAX_RELAYS; ++i) {
        ESP_RETURN_ON_ERROR(relay_set(i, (mask & (1U << i)) != 0), TAG, "relay set all failed");
    }

    return ESP_OK;
}
