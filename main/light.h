#pragma once

#include <stddef.h>
#include <stdint.h>

#include <FastLED.h>

// The strip as a lamp: state is set from Home Assistant (MQTT JSON light), effects are
// rendered here. Real AirPlay audio has priority over it (see led_task).

enum light_effect_t : uint8_t {
	LIGHT_SOLID = 0,
	LIGHT_MUSIC,		// VU driven by light_sim_level(), no real audio
	LIGHT_FIREPLACE,
	LIGHT_CHRISTMAS,
	LIGHT_AURORA,
	LIGHT_CANDLE,
	LIGHT_EFFECT_COUNT,
};

struct light_state_t {
	bool on;
	uint8_t brightness;
	uint8_t r, g, b;	// used by Solid
	light_effect_t effect;
	bool music;	// light-music overlay on top of the lamp, whatever its state
};

light_state_t light_get(void);

// Apply a Home Assistant JSON light command. Returns false if it is not valid.
bool light_command_json(const char *data, size_t len);

// Overlay on/off; the lamp underneath keeps its state and returns when it is switched off.
void light_set_music(bool on);

// State for the MQTT state topic. Returns length or -1 if truncated.
int light_state_json(char *buf, size_t cap);

const char *light_effect_name(int effect);

// Draw one frame of any effect except Music.
void light_render(const light_state_t &st, CRGB *leds, int count, uint32_t now_ms);

// Pseudo-music level, same 0..500 scale as pcm_to_level().
float light_sim_level(uint32_t now_ms);
