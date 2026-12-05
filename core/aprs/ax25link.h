// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// One AX.25 2.0 connection (docs/spec/packet.md): connect (SABM / UA), disconnect (DISC / UA, DM), numbered I frames
// modulo 8 with a window, acknowledged by RR, REJ and RNR, repeated after T1, given up after N2 tries. What a terminal
// on a packet node (FlexNet, BPQ, a mailbox) needs. A station that connects to us while the link is free is taken.
// Frames go out through io.out, received data comes in through io.data. Pure: no RTOS, no board, no clock of its own.
#ifndef RFOUNDRY_AX25LINK_H
#define RFOUNDRY_AX25LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "aprs/ax25.h"

#define AX25L_PACLEN		128u	// information bytes in an I frame
#define AX25L_WINDOW		4u	// I frames sent and not yet acknowledged
#define AX25L_N2		10u	// tries before the link is given up
#define AX25L_T1_MS		8000u	// no answer: send again (more per digipeater, AX25L_T1_DIGI_MS)
#define AX25L_T1_DIGI_MS	4000u
#define AX25L_T2_MS		1500u	// an I frame is acknowledged this much later (more may come first)
#define AX25L_TXBUF		512u	// bytes waiting for room in the window
#define AX25L_MAX_DIGIS		2u
#define AX25L_FRAME_MAX		(AX25_ADDR_BYTES * (2u + AX25L_MAX_DIGIS) + 2u + AX25L_PACLEN)

typedef enum { AX25L_FREE, AX25L_CONNECTING, AX25L_CONNECTED, AX25L_DISCONNECTING } ax25l_state_t;

typedef enum {
	AX25L_EV_CONNECTED,	// our connect was answered
	AX25L_EV_INCOMING,	// a station connected to us
	AX25L_EV_DISCONNECTED,	// either side ended it
	AX25L_EV_BUSY,		// the station refused (DM)
	AX25L_EV_TIMEOUT,	// no answer after N2 tries
} ax25l_event_t;

typedef struct {
	void (*out)(const uint8_t *frame, size_t n, void *ctx);	// a frame to send (no FCS)
	void (*data)(const uint8_t *d, size_t n, void *ctx);	// data that came in, in order
	void (*event)(ax25l_event_t ev, void *ctx);
	void *ctx;
} ax25l_io_t;

typedef struct {
	ax25l_io_t io;
	ax25_addr_t me, peer;
	ax25_addr_t digi[AX25L_MAX_DIGIS];
	uint8_t ndigi;
	uint8_t state;		// ax25l_state_t
	uint8_t vs, va, vr;	// next to send, oldest unacknowledged, next expected
	uint8_t tries;
	bool t1_on, ack_due, rej_sent, peer_busy;
	uint32_t t1_at, t2_at;
	uint8_t sent[AX25L_WINDOW][AX25L_PACLEN];	// I frames until acknowledged, slot N(S) % window
	uint8_t sent_len[AX25L_WINDOW];
	uint8_t tx[AX25L_TXBUF];
	uint16_t tx_head, tx_len;
} ax25l_t;

void ax25l_init(ax25l_t *l, const ax25_addr_t *me, const ax25l_io_t *io);
// Our callsign changed: only while free
void ax25l_set_me(ax25l_t *l, const ax25_addr_t *me);
// Connect to peer over up to AX25L_MAX_DIGIS digipeaters. False when the link is not free
bool ax25l_connect(ax25l_t *l, const ax25_addr_t *peer, const ax25_addr_t *digi, uint8_t ndigi, uint32_t now_ms);
void ax25l_disconnect(ax25l_t *l, uint32_t now_ms);
// Data to send; returns the bytes taken (less when the buffer is full)
size_t ax25l_write(ax25l_t *l, const uint8_t *d, size_t n, uint32_t now_ms);
// A frame heard on the air. True when it was for this link (to us, through all its digipeaters)
bool ax25l_rx(ax25l_t *l, const ax25_frame_t *f, uint32_t now_ms);
void ax25l_tick(ax25l_t *l, uint32_t now_ms);
// Bytes not yet acknowledged by the other side (waiting or in the window)
size_t ax25l_pending(const ax25l_t *l);

#endif
