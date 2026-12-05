// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// K5 SMS as Manchester-coded direct FSK (k5fsk.h)
#include <string.h>
#include "config.h"
#include "aprs/k5fsk.h"

#if CONFIG_APRS_RX

#define HALF		0x80000000u
#define WIN_HI		0xA6666666u	// a chip is summed where the clock is within 0.35 of its center
#define WIN_LO		0x5999999Au
#define SYNC_ERRS	2		// chips of the 32 sync chips that may be wrong
#define PRE_EDGES	13		// of the 15 chip boundaries ahead of the sync, this many must change

uint16_t k5fsk_manchester(uint8_t b)
{
	uint16_t w = 0;
	for (int k = 7; k >= 0; k--)
		w = (uint16_t)((w << 2) | (((b >> k) & 1u) != 0 ? 2u : 1u));
	return w;
}

// Where word bit b goes on the air (0 = first) in a variant
static unsigned air_pos(unsigned b, uint8_t variant)
{
	unsigned byte = b >> 3, bit = b & 7u;
	bool first = (variant & K5FSK_V_LOWFIRST) != 0 ? byte == 0 : byte == 1;
	unsigned at = (variant & K5FSK_V_LSBFIRST) != 0 ? bit : 7u - bit;
	return (first ? 0u : 8u) + at;
}

void k5fsk_word_chips(uint16_t w, uint8_t variant, uint8_t *chips)
{
	for (unsigned b = 0; b < 16u; b++) {
		uint8_t c = (uint8_t)((w >> b) & 1u);
		chips[air_pos(b, variant)] = (variant & K5FSK_V_INVERT) != 0 ? (uint8_t)(c ^ 1u) : c;
	}
}

static void put(uint8_t *out, unsigned *n, const uint8_t *chips, unsigned count)
{
	for (unsigned i = 0; i < count; i++, (*n)++)
		if (chips[i] != 0)
			out[*n >> 3] |= (uint8_t)(1u << (*n & 7u));
}

void k5fsk_frame(const uint8_t *pkt, uint8_t variant, uint8_t *out)
{
	memset(out, 0, K5FSK_FRAME_BYTES);
	unsigned n = 0;
	uint8_t c[16];
	for (unsigned i = 0; i < K5FSK_PREAMBLE / 2u; i++) {
		k5fsk_word_chips(0xAAAAu, variant, c);
		put(out, &n, c, 16);
	}
	for (unsigned i = 0; i < 2u; i++) {
		k5fsk_word_chips(K5FSK_SYNC, variant, c);
		put(out, &n, c, 16);
	}
	for (unsigned i = 0; i < K5FSK_BYTES; i++) {
		k5fsk_word_chips(k5fsk_manchester(pkt[i]), variant, c);
		put(out, &n, c, 16);
	}
	k5fsk_word_chips(0xAAAAu, variant, c);
	put(out, &n, c, 16);
}

// --- The receiver ---

void k5fsk_rx_init(k5fsk_rx_t *d, uint32_t rate_hz)
{
	memset(d, 0, sizeof(*d));
	if (rate_hz == 0)
		rate_hz = 8000u;
	d->step = (uint32_t)(((uint64_t)K5FSK_BAUD << 32) / rate_hz);
	d->a = (int32_t)(411775u * 30u / rate_hz);	// 2 pi 30 Hz / rate, Q16
	if (d->a < 1)
		d->a = 1;
	d->variant = -1;
	for (uint8_t v = 0; v < 8u; v++) {
		uint8_t c[16];
		uint32_t s = 0;
		k5fsk_word_chips(K5FSK_SYNC, v, c);
		for (unsigned i = 0; i < 32u; i++)
			s = (s << 1) | c[i & 15u];
		d->sync[v] = s;
	}
}

bool k5fsk_rx_busy(const k5fsk_rx_t *d)
{
	return d->variant >= 0;
}

static void decode(k5fsk_rx_t *d, k5fsk_packet_fn packet, void *ctx)
{
	uint8_t v = (uint8_t)d->variant;
	unsigned pos[16];
	for (unsigned b = 0; b < 16u; b++)
		pos[b] = air_pos(b, v);
	uint8_t pkt[K5FSK_BYTES];
	for (unsigned i = 0; i < K5FSK_BYTES; i++) {
		const int16_t *s = &d->soft[16u * i];
		uint8_t b = 0;
		for (int k = 7; k >= 0; k--) {
			// bit 1 = chips 1 0: compare the two halves, which cancels what is left of the baseline
			int32_t hi = s[pos[2 * k + 1]], lo = s[pos[2 * k]];
			b = (uint8_t)((b << 1) | (hi > lo ? 1u : 0u));
		}
		pkt[i] = b;
	}
	if (packet != NULL)
		packet(pkt, v, ctx);
}

static void chip(k5fsk_rx_t *d, int32_t soft, k5fsk_packet_fn packet, void *ctx)
{
	if (d->variant >= 0) {
		if ((d->variant & K5FSK_V_INVERT) != 0)
			soft = -soft;
		d->soft[d->ns++] = (int16_t)(soft > 32767 ? 32767 : soft < -32767 ? -32767 : soft);
		if (d->ns >= K5FSK_PAYLOAD_CHIPS) {
			decode(d, packet, ctx);
			d->variant = -1;
			d->hist = 0;
		}
		return;
	}
	d->hist = (d->hist << 1) | (soft > 0 ? 1u : 0u);
	uint32_t pre = (uint32_t)(d->hist >> 32) & 0xFFFFu;
	if (__builtin_popcount((pre ^ (pre >> 1)) & 0x7FFFu) < PRE_EDGES)
		return;
	uint32_t got = (uint32_t)d->hist;
	for (uint8_t v = 0; v < 8u; v++) {
		if (__builtin_popcount(got ^ d->sync[v]) <= SYNC_ERRS) {
			d->variant = (int8_t)v;
			d->ns = 0;
			d->frames++;
			return;
		}
	}
}

void k5fsk_rx_feed(k5fsk_rx_t *d, const int16_t *s, size_t n, k5fsk_packet_fn packet, void *ctx)
{
	for (size_t i = 0; i < n; i++) {
		int32_t x = s[i];
		d->lp += (int32_t)(((int64_t)(x * 256 - d->lp) * d->a) >> 16);
		int32_t hp = x - (d->lp >> 8);
		bool l = hp > 0;
		if (l != d->last) {	// a transition: pull the clock toward it (0.5)
			d->last = l;
			int32_t off = (int32_t)(d->ph - HALF);
			d->ph -= (uint32_t)(int32_t)(((int64_t)off * 38) >> 8);
		}
		if (d->ph > WIN_HI || d->ph < WIN_LO) {
			d->acc += hp;
			d->cnt++;
		}
		uint32_t p0 = d->ph;
		d->ph += d->step;
		if (p0 < HALF && d->ph >= HALF) {
			int32_t soft = d->cnt != 0 ? d->acc / (int32_t)d->cnt : 0;
			d->acc = 0;
			d->cnt = 0;
			chip(d, soft, packet, ctx);
		}
	}
}
#endif
