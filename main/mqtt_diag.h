#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Connect to the MQTT broker (CONFIG_MQTT_URI) and publish diagnostics with
// Home Assistant discovery. Call after WiFi is up. No-op if MQTT_URI is empty.
void mqtt_diag_start(void);

#ifdef __cplusplus
}
#endif
