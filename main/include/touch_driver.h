#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool changed;
    uint16_t current_mask;
    uint16_t rising_mask;
    uint16_t falling_mask;
} touch_scan_result_t;

esp_err_t touch_driver_init(void);
esp_err_t touch_scan(touch_scan_result_t *result);
