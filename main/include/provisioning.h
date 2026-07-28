#ifndef PROVISIONING_H
#define PROVISIONING_H

#include <stdbool.h>
#include "esp_err.h"

/**
 * @brief Check if the device needs to be provisioned.
 *
 * This is determined by checking if critical configuration values (like Node ID or WiFi SSID)
 * are set to their default, unconfigured state.
 *
 * @return true if provisioning is needed, false otherwise.
 */
bool provisioning_needed(void);

/**
 * @brief Start the provisioning process.
 *
 * This function initializes the device in AP mode and starts a web server.
 * The web server provides a page for the user to configure the device.
 *
 * @return ESP_OK on success, or an error code on failure.
 */
esp_err_t provisioning_start(void);

#endif // PROVISIONING_H
