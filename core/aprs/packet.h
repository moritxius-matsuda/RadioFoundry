// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// Packet radio on the FM channel in use (docs/spec/packet.md): AX.25 at 1200 baud AFSK, a connection of our own
// (ax25link.h) for the terminal on the radio, and the connected-mode frames of a KISS program on the host. Unlike
// APRS, which keys up on the APRS frequency, packet frames go out on the channel the radio is on, and the demodulator
// runs there while packet is in use. The front end picks the channel (the zone's "PKT" channel) and says when the
// radio is on it. The functions take the APRS lock; packet_* below the line are the APRS engine's (lock held).
#ifndef RFOUNDRY_PACKET_H
#define RFOUNDRY_PACKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "aprs/ax25.h"

#define PACKET_RX_RING		1024u	// received text, waiting for the terminal
#define PACKET_POOL		1200u	// frames waiting for the air
#define PACKET_FRAMES		8u
#define PACKET_HOLD_MS		60000u	// after the last packet activity the channel is no longer needed

typedef struct {
	uint8_t state;		// ax25l_state_t
	char peer[12];		// "DB0ABC-1"
	uint16_t unacked;	// bytes not yet acknowledged
	uint8_t queued;		// frames waiting for the air
	uint8_t event;		// the last ax25l_event_t, counted in events
	uint16_t events;
	uint32_t rx_frames, tx_frames;
	bool wants_air;		// frames waiting, a connection, or the terminal listening
	uint32_t last_ms;	// the last activity (a frame either way, a request)
	bool host;		// the last frames came from the host's KISS port
} packet_view_t;

#if CONFIG_PACKET
// "DB0ABC" or "DB0ABC-1", via "DB0XYZ" or "DB0XYZ,DB0QRS" (NULL / "" for none). False: no callsign, a bad address,
// or a connection already
bool packet_connect(const char *call, const char *via, uint32_t now_ms);
void packet_disconnect(uint32_t now_ms);
// Text to the station we are connected to; a carriage return is added. False when not connected or the buffer full
bool packet_send_line(const char *text, uint32_t now_ms);
// Received text, up to max bytes (CR as '\n'). Returns the count
size_t packet_read(char *out, size_t max);
void packet_view(packet_view_t *v);
// The front end: the radio is on the channel packet should use (frames wait until then), and whether the terminal is
// open (only then a station connecting to us is taken)
void packet_set_channel(bool ok, bool terminal);

// --- the APRS engine (aprs_ax25.c), lock held ---
void packet_init(void);
void packet_tick(const ax25_addr_t *me, bool me_ok, uint32_t now_ms);
// A frame heard (any FM channel the demodulator runs on). True when it was packet's (not an APRS UI frame)
bool packet_rx_frame(const ax25_frame_t *f, uint32_t now_ms);
// A connected-mode frame from the host's KISS port. False: no room
bool packet_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms);
// The demodulator should run on the channel in use
bool packet_listen(void);
// Frames ready for the air: on the right channel
bool packet_rf_ready(void);
uint8_t packet_rf_count(void);
const uint8_t *packet_rf_frame(uint8_t i, uint16_t *len);
// The first n frames went out (or failed: AX.25 sends again on its own)
void packet_rf_drop(uint8_t n);
#else
static inline bool packet_listen(void) { return false; }
#endif

#endif
