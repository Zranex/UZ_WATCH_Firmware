#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the BLE Manager and start advertising as UZ WATCH
 */
esp_err_t ble_manager_init(void);

/**
 * @brief Send a media control command to the connected BLE device (Notify)
 */
void ble_manager_send_media_command(const char* command);

/**
 * @brief Check if BLE is enabled
 */
bool ble_manager_is_active(void);

/**
 * @brief Enable or disable BLE (turns off advertising & radio to save power)
 */
void ble_manager_set_active(bool enable);

/**
 * @brief Check if a BLE peer (phone) is currently connected
 */
bool ble_manager_is_connected(void);

/**
 * @brief Temporarily pause/resume BLE radio during Wi-Fi SoftAP (AirDrop Hotspot)
 *        without modifying the user's saved NVS BLE preference.
 */
void ble_manager_set_softap_pause(bool pause);

/**
 * @brief Temporarily pause unattached BLE advertising (ONLY if no phone is connected)
 *        during Wi-Fi STA association or Gemini Live streaming so Wi-Fi gets 100% 2.4GHz RF airtime.
 *        NEVER disconnects an already-connected phone.
 */
void ble_manager_set_wifi_boost(bool enable);

/**
 * @brief Self-healing check: if BLE should be advertising and isn't connected,
 *        ensure advertising as "UZ WATCH" is actively running.
 */
void ble_manager_ensure_advertising(void);

/**
 * @brief Reset Find Phone UI state when phone acknowledges stop
 */
void app_find_phone_handle_stop_ack(void);

/**
 * @brief Get cached phone battery level synced from Android Companion over BLE
 * @return true if valid battery reading has been received from phone
 */
bool ble_manager_get_phone_battery(int* out_percent, bool* out_charging, int* out_age_sec);

/**
 * @brief Request a fresh phone battery update from Android Companion over BLE
 */
void ble_manager_request_phone_battery(void);

#ifdef __cplusplus
}
#endif
