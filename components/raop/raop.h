/*
 *  (c) Philippe 2020, philippe_44@outlook.com
 *
 * This software is released under the MIT License.
 * https://opensource.org/licenses/MIT
 *
 */

#pragma once

#include "platform.h"
#include "raop_sink.h"

struct raop_ctx_s* raop_create(uint32_t host, char *name, unsigned char mac[6], int latency,
							     raop_cmd_cb_t cmd_cb, raop_data_cb_t data_cb);
void  		  raop_delete(struct raop_ctx_s *ctx);
void		  raop_abort(struct raop_ctx_s *ctx);
bool		  raop_cmd(struct raop_ctx_s *ctx, raop_event_t event, void *param);

// Session diagnostics for status pages / MQTT.
typedef struct {
	bool		connected;		// an RTSP sender is connected
	bool		streaming;		// non-silent audio within the last 15 s (bridges track gaps)
	char		peer[16];		// sender address while connected
	uint32_t	audio_age_ms;	// since last non-silent audio (UINT32_MAX = never)
	uint32_t	sessions;		// RTSP connections accepted
	uint32_t	takeovers;		// sessions taken over by a new sender
	uint32_t	refused;		// connections refused while another sender streamed
	uint32_t	drops;			// sessions ended by disconnect, error, keepalive or abort
} raop_stats_t;

void		  raop_get_stats(raop_stats_t *st);
