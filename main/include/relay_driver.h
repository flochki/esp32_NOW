#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t relay_driver_init(void);
esp_err_t relay_set(uint8_t relay_index, bool on);
uint16_t relay_get_all(void);
esp_err_t relay_set_all(uint16_t mask);
