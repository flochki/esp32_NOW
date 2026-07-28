#include "touch_driver.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

#include "app_config.h"

static const char *TAG = "touch_driver";

static uint16_t s_last_touch_mask;

static inline bool touch_bit_is_pressed(int bit)
{
#if APP_TOUCH_ACTIVE_LOW
    return bit == 0;
#else
    return bit != 0;
#endif
}

static uint16_t touch_read_hw136_mask(void)
{
    uint16_t pressed_mask = 0;

    gpio_set_level(APP_TOUCH_SCL_GPIO, 1);
    esp_rom_delay_us(2);

    for (uint8_t i = 0; i < APP_MAX_TOUCH_PADS; ++i) {
        gpio_set_level(APP_TOUCH_SCL_GPIO, 0);
        esp_rom_delay_us(2);

        int bit = gpio_get_level(APP_TOUCH_SDO_GPIO);
        if (touch_bit_is_pressed(bit)) {
            pressed_mask |= (1U << i);
        }

        gpio_set_level(APP_TOUCH_SCL_GPIO, 1);
        esp_rom_delay_us(2);
    }

    return pressed_mask;
}

esp_err_t touch_driver_init(void)
{
    gpio_config_t scl_cfg = {
        .pin_bit_mask = (1ULL << APP_TOUCH_SCL_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&scl_cfg), TAG, "touch scl gpio config failed");

    gpio_config_t sdo_cfg = {
        .pin_bit_mask = (1ULL << APP_TOUCH_SDO_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&sdo_cfg), TAG, "touch sdo gpio config failed");

    gpio_set_level(APP_TOUCH_SCL_GPIO, 1);

    s_last_touch_mask = 0;
    ESP_LOGI(TAG, "touch driver initialized (SCL=%d, SDO=%d, active_%s)",
             APP_TOUCH_SCL_GPIO,
             APP_TOUCH_SDO_GPIO,
#if APP_TOUCH_ACTIVE_LOW
             "low"
#else
             "high"
#endif
    );
    return ESP_OK;
}

esp_err_t touch_scan(touch_scan_result_t *result)
{
    if (!result) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(result, 0, sizeof(*result));

    uint16_t current = touch_read_hw136_mask();
    result->current_mask = current;
    result->rising_mask = (current & ~s_last_touch_mask);
    result->falling_mask = (~current & s_last_touch_mask);
    result->changed = (result->rising_mask | result->falling_mask) != 0;

    if (result->changed) {
        ESP_LOGI(TAG, "touch change: current=0x%04X rising=0x%04X falling=0x%04X",
                 result->current_mask, result->rising_mask, result->falling_mask);
    }

    s_last_touch_mask = current;
    return ESP_OK;
}
