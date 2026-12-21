#include "light.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"

static const char *const kNames[LIGHT_EFFECT_COUNT] = {
	"Solid", "Music", "Fireplace", "Christmas", "Aurora", "Candle",
};

static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
static light_state_t g_state = {false, 160, 255, 147, 41, LIGHT_SOLID, false};	// warm light, off

// ------------------------------------------------------------------ state

light_state_t light_get(void) {
	portENTER_CRITICAL(&g_mux);
	light_state_t st = g_state;
	portEXIT_CRITICAL(&g_mux);
	return st;
}

const char *light_effect_name(int effect) {
	return effect >= 0 && effect < LIGHT_EFFECT_COUNT ? kNames[effect] : "";
}

void light_set_music(bool on) {
	portENTER_CRITICAL(&g_mux);
	g_state.music = on;
	portEXIT_CRITICAL(&g_mux);
}

static uint8_t to_u8(double v) {
	if (!(v > 0)) return 0;
	return v > 255 ? 255 : (uint8_t)v;
}

bool light_command_json(const char *data, size_t len) {
	cJSON *root = cJSON_ParseWithLength(data, len);
	if (!root) return false;
	const cJSON *state = cJSON_GetObjectItemCaseSensitive(root, "state");
	if (!cJSON_IsString(state)) {
		cJSON_Delete(root);
		return false;
	}

	light_state_t st = light_get();
	st.on = strcmp(state->valuestring, "ON") == 0;

	const cJSON *bri = cJSON_GetObjectItemCaseSensitive(root, "brightness");
	if (cJSON_IsNumber(bri) && bri->valuedouble >= 1) st.brightness = to_u8(bri->valuedouble);

	const cJSON *color = cJSON_GetObjectItemCaseSensitive(root, "color");
	const cJSON *r = cJSON_GetObjectItemCaseSensitive(color, "r");
	const cJSON *g = cJSON_GetObjectItemCaseSensitive(color, "g");
	const cJSON *b = cJSON_GetObjectItemCaseSensitive(color, "b");
	if (cJSON_IsNumber(r) && cJSON_IsNumber(g) && cJSON_IsNumber(b)) {
		st.r = to_u8(r->valuedouble);
		st.g = to_u8(g->valuedouble);
		st.b = to_u8(b->valuedouble);
		st.effect = LIGHT_SOLID;	// picking a color leaves the animation
	}

	const cJSON *effect = cJSON_GetObjectItemCaseSensitive(root, "effect");
	if (cJSON_IsString(effect)) {
		for (int i = 0; i < LIGHT_EFFECT_COUNT; ++i) {
			if (strcmp(effect->valuestring, kNames[i]) == 0) st.effect = (light_effect_t)i;
		}
	}
	// Choosing a preset or switching off by hand ends the overlay; dimming does not.
	if (!st.on || !cJSON_IsNumber(bri) || color || effect) st.music = false;
	cJSON_Delete(root);

	portENTER_CRITICAL(&g_mux);
	g_state = st;
	portEXIT_CRITICAL(&g_mux);
	return true;
}

int light_state_json(char *buf, size_t cap) {
	light_state_t st = light_get();
	int n = snprintf(buf, cap,
		"{\"state\":\"%s\",\"brightness\":%u,\"color_mode\":\"rgb\","
		"\"color\":{\"r\":%u,\"g\":%u,\"b\":%u},\"effect\":\"%s\"}",
		st.on ? "ON" : "OFF", st.brightness, st.r, st.g, st.b, light_effect_name(st.effect));
	return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

// ------------------------------------------------------------------ noise

// Time axis of the noise: integer cell + fraction, so precision does not degrade with uptime.
struct phase_t {
	uint32_t cell;
	float frac;
};

static phase_t phase(uint32_t now_ms, uint32_t cells_per_1000s) {
	uint64_t v = (uint64_t)now_ms * cells_per_1000s;
	return {(uint32_t)(v / 1000000ULL), (float)(v % 1000000ULL) / 1e6f};
}

static float hash01(uint32_t x, uint32_t y) {
	uint32_t h = x * 374761393u + y * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= h >> 16;
	return (float)(h & 0xFFFF) / 65535.0f;
}

static float smooth(float t) { return t * t * (3.0f - 2.0f * t); }

// Smooth 2D value noise, 0..1; x must be >= 0.
static float noise(float x, const phase_t &t) {
	uint32_t xi = (uint32_t)x;
	float fx = smooth(x - (float)xi);
	float ft = smooth(t.frac);
	float a = hash01(xi, t.cell) * (1 - fx) + hash01(xi + 1, t.cell) * fx;
	float b = hash01(xi, t.cell + 1) * (1 - fx) + hash01(xi + 1, t.cell + 1) * fx;
	return a * (1 - ft) + b * ft;
}

static float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

static CRGB scaled(float r, float g, float b, float k) {
	k = clamp01(k);
	return CRGB((uint8_t)(r * k), (uint8_t)(g * k), (uint8_t)(b * k));
}

// ------------------------------------------------------------------ effects

static void render_fireplace(CRGB *leds, int count, uint32_t now) {
	const phase_t slow = phase(now, 1400), fast = phase(now, 4500), whole = phase(now, 2500);
	const float glow = 0.75f + 0.25f * noise(500.0f, whole);
	for (int i = 0; i < count; ++i) {
		float h = 0.65f * noise(i / 6.0f, slow) + 0.35f * noise(100.0f + i / 2.2f, fast);
		h = clamp01((h - 0.2f) * 1.6f) * glow;	// more contrast between tongues and embers
		// embers (dark red) -> orange -> yellow tips
		leds[i] = CRGB((uint8_t)(50 + 205 * clamp01(h * 1.6f)),
					   (uint8_t)(4 + 136 * h * h),
					   (uint8_t)(18 * h * h * h));
	}
}

static void render_christmas(CRGB *leds, int count, uint32_t now) {
	static const uint8_t kColors[][3] = {
		{255, 0, 0}, {0, 200, 20}, {255, 130, 10}, {0, 50, 255}, {200, 0, 140},
	};
	const phase_t t = phase(now, 900);
	for (int i = 0; i < count; ++i) {
		const uint8_t *c = kColors[i % 5];
		float v = noise(i * 7.0f, t);	// integer x: every LED twinkles on its own
		leds[i] = scaled(c[0], c[1], c[2], 0.06f + 0.94f * v * v * v);
	}
}

static void render_aurora(CRGB *leds, int count, uint32_t now) {
	const phase_t hue_t = phase(now, 150), val_t = phase(now, 350);
	const uint8_t drift = (uint8_t)((uint64_t)now * 256 / 180000);	// full rainbow in 3 min
	for (int i = 0; i < count; ++i) {
		uint8_t hue = (uint8_t)(drift + (int)(110.0f * noise(i / 14.0f, hue_t)));
		float v = 0.25f + 0.75f * noise(200.0f + i / 8.0f, val_t);
		leds[i] = CHSV(hue, 225, (uint8_t)(255 * v));
	}
}

static void render_candle(CRGB *leds, int count, uint32_t now) {
	const phase_t slow = phase(now, 900), fast = phase(now, 6000);
	float v = 0.20f + 0.08f * noise(0, slow) + 0.04f * noise(50.0f, fast);
	for (int i = 0; i < count; ++i) leds[i] = scaled(255, 120, 25, v);
}

void light_render(const light_state_t &st, CRGB *leds, int count, uint32_t now) {
	switch (st.effect) {
	case LIGHT_FIREPLACE: render_fireplace(leds, count, now); break;
	case LIGHT_CHRISTMAS: render_christmas(leds, count, now); break;
	case LIGHT_AURORA: render_aurora(leds, count, now); break;
	case LIGHT_CANDLE: render_candle(leds, count, now); break;
	default:
		for (int i = 0; i < count; ++i) leds[i] = CRGB(st.r, st.g, st.b);
		break;
	}
}

// ------------------------------------------------------------------ pseudo-music

static float rnd(float lo, float hi) {
	return lo + (hi - lo) * (float)(esp_random() & 0xFFFF) / 65535.0f;
}

// Beats at 90-130 BPM with accents, off-beats, changing loudness and short breaks.
float light_sim_level(uint32_t now) {
	static uint32_t last = 0, step_at = 0, section_at = 0;
	static uint32_t step = 0;
	static float step_ms = 270.0f;	// half a beat
	static float env = 0.0f, loud = 0.8f, loud_target = 0.8f;

	uint32_t dt = now - last;
	last = now;
	if (dt > 1000) {	// (re)start
		dt = 0;
		step_at = section_at = now;
	}

	if ((int32_t)(now - section_at) >= 0) {
		if (rnd(0, 1) < 0.12f) {	// break
			loud_target = 0.2f;
			section_at = now + (uint32_t)rnd(1500, 3000);
		} else {
			loud_target = rnd(0.55f, 1.0f);
			section_at = now + (uint32_t)rnd(8000, 24000);
			if (rnd(0, 1) < 0.35f) step_ms = 30000.0f / rnd(90, 130);
		}
	}

	if ((int32_t)(now - step_at) >= 0) {
		step_at = now + (uint32_t)step_ms;
		float hit = 0.0f;
		if (step % 8 == 0) hit = 1.0f;
		else if (step % 2 == 0) hit = rnd(0, 1) < 0.88f ? rnd(0.6f, 0.9f) : 0.0f;
		else if (rnd(0, 1) < 0.4f) hit = rnd(0.3f, 0.5f);
		if (hit > env) env = hit;
		step++;
	}

	env *= expf(-(float)dt / 180.0f);
	loud += (loud_target - loud) * clamp01((float)dt / 600.0f);
	return (50.0f + 350.0f * env + rnd(0, 25)) * loud;
}
