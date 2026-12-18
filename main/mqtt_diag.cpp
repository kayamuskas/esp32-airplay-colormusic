// Diagnostics to Home Assistant over MQTT (discovery).
//
//   <base>/availability   online / offline (retained, LWT)
//   <base>/state          diag_state_json(), every CONFIG_MQTT_INTERVAL_S and on AirPlay changes
//   <prefix>/<component>/<node>/<key>/config   discovery (retained)
//
// base = esp32-airplay/<mac>, node = esp32_airplay_<mac>. Disabled if CONFIG_MQTT_URI is empty.

#include "mqtt_diag.h"

#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "sdkconfig.h"

extern "C" {
#include "raop.h"
}

static const char *TAG = "mqtt_diag";

static esp_mqtt_client_handle_t g_client = nullptr;
static volatile bool g_connected = false;
static volatile bool g_need_discovery = false;
static char g_node[32];
static char g_base[48];
static char g_avty[64];
static char g_state[64];

struct entity_t {
	const char *component;	// sensor / binary_sensor
	const char *key;		// field in the state JSON
	const char *name;
	const char *extra;		// extra discovery JSON fields (with trailing comma) or ""
};

static const entity_t kEntities[] = {
	{"binary_sensor", "streaming", "AirPlay streaming",
	 "\"dev_cla\":\"running\",\"val_tpl\":\"{{ 'ON' if value_json.streaming else 'OFF' }}\","},
	{"sensor", "airplay_state", "AirPlay state", "\"ic\":\"mdi:cast-audio\","},
	{"sensor", "airplay_peer", "AirPlay sender", "\"ic\":\"mdi:lan-connect\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "rssi", "WiFi signal",
	 "\"dev_cla\":\"signal_strength\",\"unit_of_meas\":\"dBm\",\"stat_cla\":\"measurement\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "uptime", "Uptime",
	 "\"dev_cla\":\"duration\",\"unit_of_meas\":\"s\",\"stat_cla\":\"total_increasing\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "reset_reason", "Last reset reason", "\"ic\":\"mdi:restart-alert\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "wifi_disconnects", "WiFi disconnects",
	 "\"stat_cla\":\"total_increasing\",\"ic\":\"mdi:wifi-off\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "free_heap", "Free heap",
	 "\"dev_cla\":\"data_size\",\"unit_of_meas\":\"B\",\"stat_cla\":\"measurement\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "min_free_heap", "Min free heap",
	 "\"dev_cla\":\"data_size\",\"unit_of_meas\":\"B\",\"stat_cla\":\"measurement\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "sessions", "AirPlay sessions",
	 "\"stat_cla\":\"total_increasing\",\"ic\":\"mdi:counter\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "takeovers", "AirPlay takeovers",
	 "\"stat_cla\":\"total_increasing\",\"ic\":\"mdi:swap-horizontal\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "refused", "AirPlay refused",
	 "\"stat_cla\":\"total_increasing\",\"ic\":\"mdi:cancel\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "drops", "AirPlay disconnects",
	 "\"stat_cla\":\"total_increasing\",\"ic\":\"mdi:link-off\",\"ent_cat\":\"diagnostic\","},
	{"sensor", "version", "Firmware", "\"ic\":\"mdi:chip\",\"ent_cat\":\"diagnostic\","},
};

static void publish_discovery() {
	const esp_app_desc_t *app = esp_app_get_description();
	char ip[16] = "";
	esp_netif_ip_info_t ipi = {};
	esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	if (netif && esp_netif_get_ip_info(netif, &ipi) == ESP_OK) snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ipi.ip));

	char topic[128];
	char payload[768];
	for (const entity_t &e : kEntities) {
		snprintf(topic, sizeof(topic), "%s/%s/%s/%s/config", CONFIG_MQTT_DISCOVERY_PREFIX, e.component, g_node, e.key);
		bool has_tpl = strstr(e.extra, "val_tpl") != nullptr;
		char tpl[64] = "";
		if (!has_tpl) snprintf(tpl, sizeof(tpl), "\"val_tpl\":\"{{ value_json.%s }}\",", e.key);
		int n = snprintf(payload, sizeof(payload),
			"{\"name\":\"%s\",\"uniq_id\":\"%s_%s\",\"def_ent_id\":\"%s.esp32_airplay_%s\",\"stat_t\":\"%s\",%s%s"
			"\"avty_t\":\"%s\","
			"\"dev\":{\"ids\":[\"%s\"],\"name\":\"%s\",\"mdl\":\"ESP32 AirPlay VU\",\"mf\":\"DIY\","
			"\"sw\":\"%s\",\"cu\":\"http://%s/\"}}",
			e.name, g_node, e.key, e.component, e.key, g_state, tpl, e.extra,
			g_avty, g_node, CONFIG_AIRPLAY_NAME, app->version, ip);
		if (n > 0 && (size_t)n < sizeof(payload)) {
			esp_mqtt_client_publish(g_client, topic, payload, n, 1, 1);
		} else {
			ESP_LOGW(TAG, "discovery payload too long for %s", e.key);
		}
	}
	ESP_LOGI(TAG, "discovery published (%u entities)", (unsigned)(sizeof(kEntities) / sizeof(kEntities[0])));
}

static void publish_state() {
	char buf[640];
	int n = diag_state_json(buf, sizeof(buf));
	if (n > 0) esp_mqtt_client_publish(g_client, g_state, buf, n, 0, 0);
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
	(void)arg;
	(void)base;
	(void)data;
	switch ((esp_mqtt_event_id_t)id) {
	case MQTT_EVENT_CONNECTED:
		ESP_LOGI(TAG, "connected to %s", CONFIG_MQTT_URI);
		esp_mqtt_client_publish(g_client, g_avty, "online", 0, 1, 1);
		g_need_discovery = true;	// published from our task, not the MQTT task
		g_connected = true;
		break;
	case MQTT_EVENT_DISCONNECTED:
		if (g_connected) ESP_LOGW(TAG, "disconnected");
		g_connected = false;
		break;
	case MQTT_EVENT_ERROR:
		ESP_LOGW(TAG, "connection error");
		break;
	default:
		break;
	}
}

static void mqtt_task(void *arg) {
	(void)arg;
	TickType_t last = 0;
	bool prev_connected = false, prev_streaming = false;
	while (true) {
		vTaskDelay(pdMS_TO_TICKS(1000));
		if (!g_connected) continue;

		if (g_need_discovery) {
			g_need_discovery = false;
			publish_discovery();
			last = 0;	// state right after discovery
		}

		raop_stats_t rs;
		raop_get_stats(&rs);
		bool changed = rs.connected != prev_connected || rs.streaming != prev_streaming;
		prev_connected = rs.connected;
		prev_streaming = rs.streaming;

		TickType_t now = xTaskGetTickCount();
		if (changed || last == 0 || now - last >= pdMS_TO_TICKS(CONFIG_MQTT_INTERVAL_S * 1000)) {
			publish_state();
			last = now ? now : 1;
		}
	}
}

void mqtt_diag_start(void) {
	if (g_client || CONFIG_MQTT_URI[0] == '\0') {
		if (CONFIG_MQTT_URI[0] == '\0') ESP_LOGI(TAG, "MQTT disabled (empty MQTT_URI)");
		return;
	}

	uint8_t mac[6];
	esp_read_mac(mac, ESP_MAC_WIFI_STA);
	snprintf(g_node, sizeof(g_node), "esp32_airplay_%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	snprintf(g_base, sizeof(g_base), "esp32-airplay/%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	snprintf(g_avty, sizeof(g_avty), "%s/availability", g_base);
	snprintf(g_state, sizeof(g_state), "%s/state", g_base);

	esp_mqtt_client_config_t cfg = {};
	cfg.broker.address.uri = CONFIG_MQTT_URI;
	cfg.credentials.username = CONFIG_MQTT_USER[0] ? CONFIG_MQTT_USER : nullptr;
	cfg.credentials.client_id = g_node;
	cfg.credentials.authentication.password = CONFIG_MQTT_PASSWORD[0] ? CONFIG_MQTT_PASSWORD : nullptr;
	cfg.session.last_will.topic = g_avty;
	cfg.session.last_will.msg = "offline";
	cfg.session.last_will.qos = 1;
	cfg.session.last_will.retain = 1;
	cfg.session.keepalive = 30;
	cfg.network.reconnect_timeout_ms = 10000;
	cfg.buffer.size = 1024;
	cfg.task.stack_size = 4096;	// plain TCP, no TLS

	g_client = esp_mqtt_client_init(&cfg);
	if (!g_client) {
		ESP_LOGE(TAG, "client init failed");
		return;
	}
	esp_mqtt_client_register_event(g_client, MQTT_EVENT_ANY, mqtt_event, nullptr);
	esp_mqtt_client_start(g_client);
	xTaskCreate(mqtt_task, "mqtt_diag", 4096, nullptr, 2, nullptr);
	ESP_LOGI(TAG, "MQTT diagnostics -> %s as %s", CONFIG_MQTT_URI, g_node);
}
