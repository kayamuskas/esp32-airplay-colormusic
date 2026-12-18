#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Capture all esp_log output (and RAOP logs) into a RAM ring buffer as well as UART.
// Call first thing in app_main.
void diag_init(void);

// Copy the buffered log, oldest line first. Returns bytes written (no NUL).
size_t diag_log_snapshot(char *dst, size_t cap);
size_t diag_log_capacity(void);

// WiFi disconnect bookkeeping (called from the WiFi event handler).
void diag_note_wifi_disconnect(uint8_t reason);

// Short name of the reason for the last reset: power_on, sw, panic, task_wdt, brownout, ...
const char *diag_reset_reason(void);

// Flat JSON object with everything we know: firmware, WiFi, memory, AirPlay session.
// Used for GET / and the MQTT state topic. Returns length or -1 if truncated.
int diag_state_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
