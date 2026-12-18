#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Start the HTTP server: GET / (status JSON), POST /ota (firmware upload).
void ota_server_start(void);

// Confirm the running image after a successful start (cancels rollback).
void ota_mark_app_valid(void);

#ifdef __cplusplus
}
#endif
