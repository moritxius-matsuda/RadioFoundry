// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// POCSAG 1200 receive and a CTCSS finder on the FM receive audio (pager.h)
#include "aprs/pager.h"

#include <math.h>
#include <string.h>

#define SYNC	0x7CD215D8u
#define IDLE	0x7A89C197u
#define GEN	0x769u		// BCH(31,21): x^10 + x^9 + x^8 + x^6 + x^5 + x^3 + 1
#define BAUD	1200u
#define RING	4u

// --- codewords ---

static uint32_t bch_rem(uint32_t v31)	// remainder of a 31-bit word divided by the generator
{
	for (int i = 30; i >= 10; i--)
		if (v31 & (1u << i))
			v31 ^= GEN << (i - 10);
	return v31 & 0x3FFu;
}

static bool even(uint32_t v)
{
	v ^= v >> 16;
	v ^= v >> 8;
	v ^= v >> 4;
	v ^= v >> 2;
	v ^= v >> 1;
	return (v & 1u) == 0;
}

bool pager_cw_ok(uint32_t cw) { return bch_rem(cw >> 1) == 0 && even(cw); }

uint32_t pager_cw_fix(uint32_t cw)
{
	if (pager_cw_ok(cw))
		return cw;
	for (int i = 0; i < 32; i++) {
		uint32_t c = cw ^ (1u << i);
		if (pager_cw_ok(c))
			return c;
	}
	return 0;
}

uint32_t pager_cw_make(uint32_t info21)
{
	uint32_t v31 = (info21 & 0x1FFFFFu) << 10;
	v31 |= bch_rem(v31);
	uint32_t cw = v31 << 1;
	return even(cw) ? cw : cw | 1u;
}

// --- state ---

static struct {
	bool on, tone_on;
	uint32_t ric[2];
	// slicer and clock
	uint32_t rate;
	int32_t lp, dc;
	bool level;
	uint32_t phase, step;
	// framing: 0 hunt, 1 in a batch, 2 the sync between batches
	uint8_t mode;
	bool inv;
	uint32_t reg;
	uint8_t nbits, idx;
	uint32_t words;
	// the page being collected
	bool active;
	pager_msg_t cur;
	size_t len;
	uint8_t acc, nacc;
	// pages for the UI
	pager_msg_t ring[RING];
	volatile uint8_t head, tail;
	// CTCSS finder: audio decimated to about 1 kHz, Goertzel over GN samples
	uint32_t dec_n, dec_i;
	int32_t dec_sum;
	float s1[50], s2[50], coef[50];
	uint16_t gn;
	uint16_t cand, tone;
	uint8_t hits, misses;
} p;

static const uint16_t CTCSS[50] = { 670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072,
	1109, 1148, 1188, 1230, 1273, 1318, 1365, 1413, 1462, 1500, 1514, 1567, 1598, 1622, 1655, 1679, 1713, 1738,
	1773, 1799, 1835, 1862, 1899, 1928, 1966, 1995, 2035, 2065, 2107, 2181, 2257, 2291, 2336, 2418, 2503 };
#define GN	500u	// 0.5 s at 1 kHz: 2 Hz bins, the tones are 2.4 Hz or more apart

void pager_set(bool on, uint32_t ric1, uint32_t ric2)
{
	p.on = on;
	p.ric[0] = ric1;
	p.ric[1] = ric2;
}

void pager_tone_find(bool on)
{
	if (on && !p.tone_on) {
		p.tone = p.cand = 0;
		p.hits = p.misses = 0;
	}
	p.tone_on = on;
}

bool pager_wanted(void) { return (p.on && (p.ric[0] != 0 || p.ric[1] != 0)) || p.tone_on; }

uint16_t pager_tone(void) { return p.tone_on ? p.tone : 0; }

uint32_t pager_codewords(void) { return p.words; }

bool pager_take(pager_msg_t *out)
{
	if (p.tail == p.head)
		return false;
	*out = p.ring[p.tail];
	p.tail = (uint8_t)((p.tail + 1u) % RING);
	return true;
}

static void goertzel_reset(void)
{
	memset(p.s1, 0, sizeof p.s1);
	memset(p.s2, 0, sizeof p.s2);
	p.gn = 0;
}

void pager_rx_start(uint32_t rate_hz)
{
	p.rate = rate_hz ? rate_hz : 8000u;
	p.lp = p.dc = 0;
	p.phase = 0;
	p.step = (uint32_t)(((uint64_t)BAUD << 32) / p.rate);
	p.mode = 0;
	p.reg = 0;
	p.active = false;
	p.dec_n = p.rate / 1000u ? p.rate / 1000u : 1u;
	p.dec_i = 0;
	p.dec_sum = 0;
	const float fs = (float)p.rate / (float)p.dec_n;
	for (int i = 0; i < 50; i++)
		p.coef[i] = 2.0f * cosf(2.0f * 3.14159265f * ((float)CTCSS[i] / 10.0f) / fs);
	goertzel_reset();
}

// --- pages ---

static void finish(void)
{
	if (!p.active)
		return;
	p.active = false;
	if (p.len == 0)
		strcpy(p.cur.text, "TONE");
	else
		p.cur.text[p.len] = 0;
	uint8_t next = (uint8_t)((p.head + 1u) % RING);
	if (next == p.tail)
		return;	// the UI is behind: the oldest stays, this one goes
	p.ring[p.head] = p.cur;
	p.head = next;
}

static void put(char c)
{
	if (p.len < PAGER_TEXT_MAX && (c >= 0x20 || c == '\n'))
		p.cur.text[p.len++] = c == '\n' ? ' ' : c;
}

static void message_word(uint32_t cw)
{
	uint32_t data = (cw >> 11) & 0xFFFFFu;
	if (p.cur.func == 0) {	// numeric: 5 digits of 4 bits, each sent LSB first
		static const char NUM[] = "0123456789*U -)(";
		for (int k = 4; k >= 0; k--) {
			uint32_t n = (data >> (k * 4)) & 0xFu;
			n = ((n & 1u) << 3) | ((n & 2u) << 1) | ((n & 4u) >> 1) | ((n & 8u) >> 3);
			put(NUM[n]);
		}
		return;
	}
	for (int b = 19; b >= 0; b--) {	// 7-bit characters, LSB first
		p.acc |= (uint8_t)(((data >> b) & 1u) << p.nacc);
		if (++p.nacc == 7) {
			put((char)p.acc);
			p.acc = p.nacc = 0;
		}
	}
}

static void codeword(uint32_t cw, uint8_t frame)
{
	p.words++;
	cw = pager_cw_fix(cw);
	if (cw == 0) {
		finish();	// a word lost: the page so far is all there is
		return;
	}
	if (cw == IDLE) {
		finish();
		return;
	}
	if ((cw & 0x80000000u) == 0) {	// address
		finish();
		uint32_t ric = (((cw >> 13) & 0x3FFFFu) << 3) | frame;
		if ((p.ric[0] != 0 && ric == p.ric[0]) || (p.ric[1] != 0 && ric == p.ric[1])) {
			p.active = true;
			p.cur.ric = ric;
			p.cur.func = (uint8_t)((cw >> 11) & 3u);
			p.len = 0;
			p.acc = p.nacc = 0;
		}
		return;
	}
	if (p.active)
		message_word(cw);
}

static void bit(bool b)
{
	p.reg = (p.reg << 1) | (b ? 1u : 0u);
	switch (p.mode) {
	case 0:
		if (p.reg == SYNC || p.reg == ~SYNC) {
			p.inv = p.reg != SYNC;
			p.mode = 1;
			p.nbits = p.idx = 0;
		}
		break;
	case 1:
		if (++p.nbits < 32)
			break;
		p.nbits = 0;
		codeword(p.inv ? ~p.reg : p.reg, (uint8_t)(p.idx / 2u));
		if (++p.idx == 16) {
			p.mode = 2;
			p.idx = 0;
		}
		break;
	default:
		if (++p.nbits < 32)
			break;
		p.nbits = 0;
		if ((p.inv ? ~p.reg : p.reg) == SYNC || pager_cw_fix(p.inv ? ~p.reg : p.reg) == SYNC) {
			p.mode = 1;
		} else {
			finish();
			p.mode = 0;
		}
		break;
	}
}

// --- CTCSS ---

static void tone_sample(float y)
{
	for (int i = 0; i < 50; i++) {
		float s0 = y + p.coef[i] * p.s1[i] - p.s2[i];
		p.s2[i] = p.s1[i];
		p.s1[i] = s0;
	}
	if (++p.gn < GN)
		return;
	float best = 0.0f, sum = 0.0f;
	int bi = -1;
	for (int i = 0; i < 50; i++) {
		float pw = p.s1[i] * p.s1[i] + p.s2[i] * p.s2[i] - p.coef[i] * p.s1[i] * p.s2[i];
		sum += pw;
		if (pw > best) {
			best = pw;
			bi = i;
		}
	}
	goertzel_reset();
	// the tone stands out: the other 49 together have less than its power, and it isn't silence
	bool found = bi >= 0 && best > (sum - best) && best > 1.0e6f;
	if (found && CTCSS[bi] == p.cand) {
		if (p.hits < 255)
			p.hits++;
	} else if (found) {
		p.cand = CTCSS[bi];
		p.hits = 1;
	}
	if (found) {
		p.misses = 0;
		if (p.hits >= 2)
			p.tone = p.cand;
	} else if (++p.misses >= 3) {
		p.tone = 0;
		p.hits = 0;
	}
}

// --- audio ---

void pager_rx_audio(const int16_t *s, size_t n, uint32_t now_ms)
{
	(void)now_ms;
	if (p.rate == 0)
		return;
	for (size_t i = 0; i < n; i++) {
		int32_t x = s[i];
		if (p.tone_on) {
			p.dec_sum += x;
			if (++p.dec_i == p.dec_n) {
				tone_sample((float)p.dec_sum / (float)p.dec_n);
				p.dec_i = 0;
				p.dec_sum = 0;
			}
		}
		if (!p.on)
			continue;
		// slicer: a little smoothing, the slow average taken off
		p.lp += (x - p.lp) / 4;
		p.dc += (p.lp - p.dc) / 256;
		bool lvl = p.lp > p.dc;
		if (lvl != p.level) {	// an edge belongs half a bit away from the sampling point
			p.level = lvl;
			int32_t err = (int32_t)(p.phase - 0x80000000u);
			p.phase -= (uint32_t)(err / 4);
		}
		uint32_t next = p.phase + p.step;
		if (next < p.phase)
			bit(lvl);
		p.phase = next;
	}
}
