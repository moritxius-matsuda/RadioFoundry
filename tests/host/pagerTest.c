// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// POCSAG receive and the CTCSS finder (core/aprs/pager.c) on synthesized audio
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aprs/pager.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define RATE 8000u
static int16_t audio[RATE * 4];
static size_t na;
static double ph;	// the bit clock, in samples
static uint32_t rng = 1;

static int noise(int amp)
{
	rng = rng * 1103515245u + 12345u;
	return (int)((rng >> 16) % (uint32_t)(2 * amp + 1)) - amp;
}

// one bit of NRZ audio at 1200 bit/s, a 1 low (as an FSK receiver's discriminator gives it), smoothed and noisy
static double lp;
static void put_bit(int b, int amp)
{
	ph += (double)RATE / 1200.0;
	while (ph >= 1.0 && na < sizeof audio / sizeof audio[0]) {
		double x = b ? -amp : amp;
		lp += (x - lp) * 0.35;
		audio[na++] = (int16_t)(lp + noise(abs(amp) / 5) + 300);
		ph -= 1.0;
	}
}

static void put_word(uint32_t w, int amp)
{
	for (int i = 31; i >= 0; i--)
		put_bit((int)((w >> i) & 1u), amp);
}

// one alphanumeric page to ric, in as many batches as it takes (a long page runs on into the next batch), the rest
// idle
static void put_page(uint32_t ric, const char *text, int amp)
{
	uint32_t cw[64];
	for (int i = 0; i < 64; i++)
		cw[i] = 0x7A89C197u;
	int at = (int)(ric & 7u) * 2;
	cw[at++] = pager_cw_make(((ric >> 3) << 2) | 3u);
	uint32_t bits = 0;
	int nb = 0;
	for (const char *c = text;; c++) {
		uint8_t ch = *c ? (uint8_t)*c : 0x04;	// EOT ends the text
		for (int k = 0; k < 7; k++) {
			bits = (bits << 1) | ((ch >> k) & 1u);
			if (++nb == 20) {
				cw[at++] = pager_cw_make((1u << 20) | bits);
				bits = 0;
				nb = 0;
			}
		}
		if (!*c)
			break;
	}
	if (nb) {
		bits <<= 20 - nb;
		cw[at++] = pager_cw_make((1u << 20) | bits);
	}
	int batches = (at + 15) / 16;
	for (int i = 0; i < 576; i++)
		put_bit(i & 1, amp);
	for (int b = 0; b < batches; b++) {
		put_word(0x7CD215D8u, amp);
		for (int i = 0; i < 16; i++)
			put_word(cw[b * 16 + i], amp);
	}
	for (int i = 0; i < 64; i++)
		put_bit(i & 1, amp);
}

static void feed(void)
{
	for (size_t i = 0; i < na; i += 64)
		pager_rx_audio(audio + i, na - i < 64 ? na - i : 64, 0);
}

int main(void)
{
	// codewords: the sync and idle words are valid, one bit error is corrected
	CHECK(pager_cw_ok(0x7CD215D8u));
	CHECK(pager_cw_ok(0x7A89C197u));
	CHECK(pager_cw_fix(0x7A89C197u ^ 0x00010000u) == 0x7A89C197u);
	CHECK(pager_cw_make(0x7A89C197u >> 11) == 0x7A89C197u);

	// a page to one of our RICs comes through; another RIC is ignored
	pager_set(true, 1234567u, 0);
	pager_rx_start(RATE);
	na = 0;
	put_page(1234567u, "HELLO DAPNET", 8000);
	put_page(7654321u, "NOT FOR US", 8000);
	feed();
	pager_msg_t m;
	CHECK(pager_take(&m));
	CHECK(m.ric == 1234567u && m.func == 3);
	CHECK(strncmp(m.text, "HELLO DAPNET", 12) == 0);
	printf("page: %u \"%s\"\n", (unsigned)m.ric, m.text);
	CHECK(!pager_take(&m));

	// inverted audio works as well
	pager_rx_start(RATE);
	na = 0;
	put_page(1234567u, "INVERTED", -8000);
	feed();
	CHECK(pager_take(&m) && strncmp(m.text, "INVERTED", 8) == 0);

	// CTCSS: 88.5 Hz under noise is found, silence gives none
	pager_set(false, 0, 0);
	pager_tone_find(true);
	pager_rx_start(RATE);
	na = 0;
	for (size_t i = 0; i < RATE * 2; i++)
		audio[na++] = (int16_t)(1500.0 * sin(2.0 * 3.14159265 * 88.5 * (double)i / RATE) + noise(1500));
	feed();
	CHECK(pager_tone() == 885);
	printf("tone: %u\n", (unsigned)pager_tone());
	na = 0;
	for (size_t i = 0; i < RATE * 2; i++)
		audio[na++] = (int16_t)noise(3);
	feed();
	CHECK(pager_tone() == 0);
	pager_tone_find(false);
	CHECK(!pager_wanted());

	printf(fails ? "pagerTest: %d failed\n" : "pagerTest: all passed\n", fails);
	return fails != 0;
}
