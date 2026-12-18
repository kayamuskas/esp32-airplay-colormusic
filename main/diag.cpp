#include "diag.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"

extern "C" {
#include "raop.h"
}

// ------------------------------------------------------------------ log ring

static constexpr size_t kLogSize = 12 * 1024;
static char g_ring[kLogSize];
static size_t g_head = 0;		// next write position
static bool g_wrapped = false;
static portMUX_TYPE g_ring_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t g_uart_vprintf = nullptr;

static void ring_append(const char *s, size_t n) {
	portENTER_CRITICAL(&g_ring_mux);
	while (n > 0) {
		size_t chunk = kLogSize - g_head;
		if (chunk > n) chunk = n;
		memcpy(g_ring + g_head, s, chunk);
		g_head += chunk;
		s += chunk;
		n -= chunk;
		if (g_head == kLogSize) {
			g_head = 0;
			g_wrapped = true;
		}
	}
	portEXIT_CRITICAL(&g_ring_mux);
}

static int diag_vprintf(const char *fmt, va_list args) {
	// small buffer: this runs on the stack of whichever task logs
	char line[160];
	va_list copy;
	va_copy(copy, args);
	int n = vsnprintf(line, sizeof(line), fmt, copy);
	va_end(copy);
	if (n > 0) {
		size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
		ring_append(line, len);
		if ((size_t)n >= sizeof(line)) ring_append("…\n", 4);
	}
	return g_uart_vprintf ? g_uart_vprintf(fmt, args) : vprintf(fmt, args);
}

void diag_init(void) {
	if (!g_uart_vprintf) g_uart_vprintf = esp_log_set_vprintf(diag_vprintf);
}

void diag_log_foreach(diag_log_cb_t cb, void *arg) {
	char piece[256];
	size_t start, total;

	portENTER_CRITICAL(&g_ring_mux);
	start = g_wrapped ? g_head : 0;
	total = g_wrapped ? kLogSize : g_head;
	portEXIT_CRITICAL(&g_ring_mux);

	// new lines written meanwhile may overwrite the oldest part: harmless for a log
	for (size_t done = 0; done < total;) {
		size_t n = total - done < sizeof(piece) ? total - done : sizeof(piece);
		size_t pos = (start + done) % kLogSize;
		if (n > kLogSize - pos) n = kLogSize - pos;
		portENTER_CRITICAL(&g_ring_mux);
		memcpy(piece, g_ring + pos, n);
		portEXIT_CRITICAL(&g_ring_mux);
		if (!cb(piece, n, arg)) return;
		done += n;
	}
}

// ------------------------------------------------------------------ counters

static uint32_t g_wifi_disconnects = 0;
static uint8_t g_wifi_last_reason = 0;

void diag_note_wifi_disconnect(uint8_t reason) {
	g_wifi_disconnects++;
	g_wifi_last_reason = reason;
}

const char *diag_reset_reason(void) {
	switch (esp_reset_reason()) {
	case ESP_RST_POWERON: return "power_on";
	case ESP_RST_EXT: return "external";
	case ESP_RST_SW: return "software";
	case ESP_RST_PANIC: return "panic";
	case ESP_RST_INT_WDT: return "int_wdt";
	case ESP_RST_TASK_WDT: return "task_wdt";
	case ESP_RST_WDT: return "wdt";
	case ESP_RST_DEEPSLEEP: return "deep_sleep";
	case ESP_RST_BROWNOUT: return "brownout";
	case ESP_RST_SDIO: return "sdio";
	default: return "unknown";
	}
}

// ------------------------------------------------------------------ state

int diag_state_json(char *buf, size_t cap) {
	const esp_app_desc_t *app = esp_app_get_description();
	const esp_partition_t *running = esp_ota_get_running_partition();

	wifi_ap_record_t ap = {};
	int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;

	char ip[16] = "";
	esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	esp_netif_ip_info_t ipi = {};
	if (netif && esp_netif_get_ip_info(netif, &ipi) == ESP_OK) {
		snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ipi.ip));
	}

	raop_stats_t rs;
	raop_get_stats(&rs);
	const char *ap_state = rs.streaming ? "streaming" : (rs.connected ? "connected" : "idle");
	long long audio_age = rs.audio_age_ms == UINT32_MAX ? -1 : (long long)rs.audio_age_ms;

	int n = snprintf(buf, cap,
		"{\"version\":\"%s\",\"built\":\"%s %s\",\"idf\":\"%s\",\"partition\":\"%s\","
		"\"uptime\":%lld,\"reset_reason\":\"%s\","
		"\"ip\":\"%s\",\"rssi\":%d,\"wifi_disconnects\":%lu,\"wifi_last_reason\":%u,"
		"\"free_heap\":%lu,\"min_free_heap\":%lu,\"largest_block\":%lu,"
		"\"airplay_state\":\"%s\",\"streaming\":%s,\"airplay_peer\":\"%s\",\"audio_age_ms\":%lld,"
		"\"sessions\":%lu,\"takeovers\":%lu,\"refused\":%lu,\"drops\":%lu}",
		app->version, app->date, app->time, app->idf_ver, running ? running->label : "?",
		(long long)(esp_timer_get_time() / 1000000LL), diag_reset_reason(),
		ip, rssi, (unsigned long)g_wifi_disconnects, (unsigned)g_wifi_last_reason,
		(unsigned long)esp_get_free_heap_size(), (unsigned long)esp_get_minimum_free_heap_size(),
		(unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
		ap_state, rs.streaming ? "true" : "false", rs.peer, audio_age,
		(unsigned long)rs.sessions, (unsigned long)rs.takeovers,
		(unsigned long)rs.refused, (unsigned long)rs.drops);
	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
