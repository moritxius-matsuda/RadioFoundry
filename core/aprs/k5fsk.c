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
#define EMIT		0x66666666u	// and handed on once the clock is past 0.4 (and before 0.9)
#define EMIT_END	0xE6666666u
#define SYNC_ERRS	1		// of the 16 pair decisions of the sync, this many may be wrong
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

// Where each lane puts the chip edges, past 0.5 of the clock: 0, 0.1, 0.2, 0.3 chip
static const uint32_t LANE_OFFSET[K5FSK_LANES] = { 0u, 0x1999999Au, 0x33333333u, 0x4CCCCCCDu };

static void lane_reset(k5fsk_lane_t *l)
{
	l->hist = 0;
	l->pd = 0;
	l->prev = 0;
	l->variant = -1;
	l->n = 0;
}

void k5fsk_rx_init(k5fsk_rx_t *d, uint32_t rate_hz)
{
	memset(d, 0, sizeof(*d));
	if (rate_hz == 0)
		rate_hz = 8000u;
	d->step = (uint32_t)(((uint64_t)K5FSK_BAUD << 32) / rate_hz);
	d->a = (int32_t)(411775u * 30u / rate_hz);	// 2 pi 30 Hz / rate, Q16
	if (d->a < 1)
		d->a = 1;
	for (uint8_t v = 0; v < 8u; v++) {
		uint8_t c[16];
		uint32_t e = 0;
		k5fsk_word_chips(K5FSK_SYNC, v, c);
		for (unsigned i = 0; i < 16u; i++)	// pair i of the two words: chips 2i, 2i + 1
			if (c[(2u * i) & 15u] != 0)
				e |= 1u << (2u * (15u - i));
		d->sync[v] = e;
	}
	for (unsigned i = 0; i < K5FSK_LANES; i++)
		lane_reset(&d->lane[i]);
}

bool k5fsk_rx_busy(const k5fsk_rx_t *d)
{
	for (unsigned i = 0; i < K5FSK_LANES; i++)
		if (d->lane[i].variant >= 0)
			return true;
	return false;
}

// A lane's payload is in: the bytes from the pair decisions
static void decode(k5fsk_rx_t *d, k5fsk_lane_t *l, k5fsk_packet_fn packet, void *ctx)
{
	uint8_t v = (uint8_t)l->variant;
	uint8_t inv = (v & K5FSK_V_INVERT) != 0 ? 1u : 0u;
	unsigned pos[8];
	for (unsigned k = 0; k < 8u; k++)
		pos[k] = air_pos(2u * k + 1u, v);	// where the first chip of bit k's pair (chips 1 0 for a 1) goes
	uint8_t pkt[K5FSK_BYTES];
	for (unsigned i = 0; i < K5FSK_BYTES; i++) {
		uint8_t b = 0;
		for (int k = 7; k >= 0; k--) {
			unsigned p = pos[k];
			// the pair's decision is "earlier chip higher": a 1 when bit 2k + 1 goes first, a 0 when it goes second
			uint8_t bit = (uint8_t)(((l->pairs[i] >> (p >> 1)) & 1u) ^ (p & 1u) ^ inv);
			b = (uint8_t)((b << 1) | bit);
		}
		pkt[i] = b;
	}
	lane_reset(l);
	if (packet != NULL && packet(pkt, v, ctx))
		for (unsigned i = 0; i < K5FSK_LANES; i++)
			lane_reset(&d->lane[i]);	// the others have the same frame
}

static void chip(k5fsk_rx_t *d, k5fsk_lane_t *l, int32_t soft, k5fsk_packet_fn packet, void *ctx)
{
	if (l->variant >= 0) {
		if ((l->n & 1u) == 0) {
			l->prev = soft;
		} else {
			unsigned w = l->n >> 4, pair = (l->n & 15u) >> 1;
			if (pair == 0)
				l->pairs[w] = 0;
			if (l->prev > soft)
				l->pairs[w] |= (uint8_t)(1u << pair);
		}
		if (++l->n >= K5FSK_PAYLOAD_CHIPS)
			decode(d, l, packet, ctx);
		return;
	}
	l->hist = (l->hist << 1) | (soft > 0 ? 1u : 0u);
	l->pd = (l->pd << 1) | (l->prev > soft ? 1u : 0u);
	l->prev = soft;
	uint32_t pre = (uint32_t)(l->hist >> 32) & 0xFFFFu;
	if (__builtin_popcount((pre ^ (pre >> 1)) & 0x7FFFu) < PRE_EDGES)
		return;
	uint32_t got = (uint32_t)l->pd;
	for (uint8_t v = 0; v < 8u; v++) {
		if (__builtin_popcount((got ^ d->sync[v]) & 0x55555555u) <= SYNC_ERRS) {
			l->variant = (int8_t)v;
			l->n = 0;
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
		bool sign = hp > 0, cross = sign != d->last;
		uint32_t back = 0;	// how long ago the zero crossing was, in clock phase (linear between the samples)
		if (cross) {
			d->last = sign;
			if (hp != d->prevhp)
				back = (uint32_t)(((int64_t)hp * d->step) / (hp - d->prevhp));
		}
		d->prevhp = hp;
		for (unsigned k = 0; k < K5FSK_LANES; k++) {
			k5fsk_lane_t *l = &d->lane[k];
			if (cross) {	// an edge: pull this lane's clock toward it
				int32_t off = (int32_t)(l->ph - back - HALF - LANE_OFFSET[k]);
				l->ph -= (uint32_t)(int32_t)(((int64_t)off * 38) >> 8);
			}
			if (l->ph > WIN_HI || l->ph < WIN_LO) {
				l->acc += hp;
				l->cnt++;
			}
			// once per clock cycle, after the window (an edge's pull can't make it twice)
			if (l->armed && l->ph >= EMIT && l->ph < EMIT_END) {
				int32_t soft = l->cnt != 0 ? l->acc / (int32_t)l->cnt : 0;
				l->acc = 0;
				l->cnt = 0;
				l->armed = false;
				chip(d, l, soft, packet, ctx);
			}
			uint32_t p0 = l->ph;
			l->ph += d->step;
			if (l->ph < p0)
				l->armed = true;
		}
	}
}
#endif
