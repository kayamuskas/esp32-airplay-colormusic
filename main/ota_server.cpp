// HTTP firmware update ("over the air").
//
//   GET  /       -> JSON status (diag_state_json: firmware, WiFi, memory, AirPlay)
//   GET  /log    -> last ~12 KB of the device log (RAM, lost on reboot)
//   POST /ota    -> body is the raw application image (build/<project>.bin);
//                   written to the inactive OTA slot, then the device reboots
//
// A new image boots in "pending verify" state (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE):
// ota_mark_app_valid() confirms it once WiFi and AirPlay are up. If the new image
// crashes or reboots before that, the bootloader returns to the previous one.

#include "ota_server.h"

#include <stdlib.h>
#include "diag.h"

#include <string.h>

#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "ota";

static httpd_handle_t g_server = nullptr;
static volatile bool g_ota_busy = false;

static bool check_token(httpd_req_t *req) {
	const char *expected = CONFIG_OTA_TOKEN;
	if (expected[0] == '\0') return true;

	char got[64] = {0};
	if (httpd_req_get_hdr_value_str(req, "X-OTA-Token", got, sizeof(got)) != ESP_OK) return false;
	return strcmp(got, expected) == 0;
}

static esp_err_t status_get(httpd_req_t *req) {
	char buf[640];
	int n = diag_state_json(buf, sizeof(buf) - 1);
	if (n < 0) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "status too long");
	buf[n++] = '\n';
	httpd_resp_set_type(req, "application/json");
	return httpd_resp_send(req, buf, n);
}

static esp_err_t log_get(httpd_req_t *req) {
	size_t cap = diag_log_capacity();
	char *buf = (char *)malloc(cap);
	if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
	size_t n = diag_log_snapshot(buf, cap);
	httpd_resp_set_type(req, "text/plain; charset=utf-8");
	esp_err_t err = httpd_resp_send(req, buf, n);
	free(buf);
	return err;
}

static void reboot_task(void *arg) {
	(void)arg;
	vTaskDelay(pdMS_TO_TICKS(500));
	esp_restart();
}

static esp_err_t ota_post(httpd_req_t *req) {
	if (!check_token(req)) {
		httpd_resp_set_status(req, "401 Unauthorized");
		return httpd_resp_sendstr(req, "bad or missing X-OTA-Token\n");
	}
	if (g_ota_busy) {
		httpd_resp_set_status(req, "409 Conflict");
		return httpd_resp_sendstr(req, "update already in progress\n");
	}

	const esp_partition_t *target = esp_ota_get_next_update_partition(nullptr);
	if (!target) {
		httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no OTA partition (flash once over USB with the OTA partition table)");
		return ESP_FAIL;
	}
	if (req->content_len <= 0 || req->content_len > target->size) {
		httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "image size is 0 or larger than the OTA slot");
		return ESP_FAIL;
	}

	g_ota_busy = true;
	ESP_LOGI(TAG, "receiving %d bytes into %s", req->content_len, target->label);

	esp_ota_handle_t handle = 0;
	esp_err_t err = esp_ota_begin(target, req->content_len, &handle);
	if (err != ESP_OK) {
		g_ota_busy = false;
		httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
		return ESP_FAIL;
	}

	static char chunk[4096];
	int remaining = req->content_len;
	int last_pct = -1;
	while (remaining > 0) {
		int got = httpd_req_recv(req, chunk, remaining < (int)sizeof(chunk) ? remaining : (int)sizeof(chunk));
		if (got == HTTPD_SOCK_ERR_TIMEOUT) continue;
		if (got <= 0) {
			ESP_LOGE(TAG, "receive failed (%d)", got);
			esp_ota_abort(handle);
			g_ota_busy = false;
			return ESP_FAIL;
		}
		err = esp_ota_write(handle, chunk, got);
		if (err != ESP_OK) {
			ESP_LOGE(TAG, "write failed: %s", esp_err_to_name(err));
			esp_ota_abort(handle);
			g_ota_busy = false;
			httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
			return ESP_FAIL;
		}
		remaining -= got;
		int pct = (int)(100LL * (req->content_len - remaining) / req->content_len);
		if (pct / 10 != last_pct / 10) {
			ESP_LOGI(TAG, "%d%%", pct);
			last_pct = pct;
		}
	}

	// esp_ota_end validates the image (magic, checksum, chip) before we switch to it
	err = esp_ota_end(handle);
	if (err == ESP_OK) err = esp_ota_set_boot_partition(target);
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "image rejected: %s", esp_err_to_name(err));
		g_ota_busy = false;
		httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(err));
		return ESP_FAIL;
	}

	ESP_LOGI(TAG, "update written to %s, rebooting", target->label);
	httpd_resp_sendstr(req, "OK, rebooting\n");
	xTaskCreate(reboot_task, "ota_reboot", 2048, nullptr, 5, nullptr);
	return ESP_OK;
}

void ota_server_start(void) {
	if (g_server) return;

	httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
	cfg.server_port = 80;
	cfg.ctrl_port = 32769;
	cfg.recv_wait_timeout = 15;
	cfg.stack_size = 6144;

	if (httpd_start(&g_server, &cfg) != ESP_OK) {
		ESP_LOGE(TAG, "HTTP server start failed");
		g_server = nullptr;
		return;
	}

	static const httpd_uri_t status = {"/", HTTP_GET, status_get, nullptr};
	static const httpd_uri_t ota = {"/ota", HTTP_POST, ota_post, nullptr};
	static const httpd_uri_t log = {"/log", HTTP_GET, log_get, nullptr};
	httpd_register_uri_handler(g_server, &status);
	httpd_register_uri_handler(g_server, &log);
	httpd_register_uri_handler(g_server, &ota);
	ESP_LOGI(TAG, "HTTP OTA server on port 80 (POST /ota)%s", CONFIG_OTA_TOKEN[0] ? ", token required" : "");
}

void ota_mark_app_valid(void) {
	const esp_partition_t *running = esp_ota_get_running_partition();
	esp_ota_img_states_t state;
	if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
		if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
			ESP_LOGI(TAG, "new firmware confirmed, rollback cancelled");
		}
	}
}
