// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// K5 SMS over DTMF (core/aprs/k5sms.c): packet layout and CRC, the digit form, the DTMF decoder on synthesized
// audio (speeds, levels, noise, repeated digits) and the engine's message / ack exchange between two stations
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aprs/k5sms.h"

static int fails;
#define CHECK(c)                                                                                                       \
	do {                                                                                                           \
		if (!(c)) {                                                                                            \
			printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                             \
			fails++;                                                                                       \
		}                                                                                                      \
	} while (0)

#define RATE 8000u
static const double ROW[4] = { 697, 770, 852, 941 }, COL[4] = { 1209, 1336, 1477, 1633 };
static const char *KEYS = "123A456B789C*0#D";
static int16_t audio[RATE * 40];
static uint32_t seed = 1;

static double noise(void)
{
	seed = seed * 1103515245u + 12345u;
	return ((double)(seed >> 8 & 0xFFFF) / 32768.0) - 1.0;
}

// The digits as audio: tone / pause per digit, then the end pause; noise_amp of uniform noise on top
static size_t synth(const char *digits, unsigned on_ms, unsigned off_ms, double amp, double noise_amp)
{
	size_t n = 0;
	for (int i = 0; i < 2000; i++)
		audio[n++] = (int16_t)(noise_amp * noise());
	for (const char *d = digits; *d != '\0'; d++) {
		int k = (int)(strchr(KEYS, *d) - KEYS);
		double fr = ROW[k / 4], fc = COL[k % 4];
		for (unsigned i = 0; i < on_ms * RATE / 1000u; i++, n++)
			audio[n] = (int16_t)(amp * (sin(2 * 3.14159265358979 * fr * i / RATE) + sin(2 * 3.14159265358979 * fc * i / RATE)) +
					     noise_amp * noise());
		for (unsigned i = 0; i < off_ms * RATE / 1000u; i++, n++)
			audio[n] = (int16_t)(noise_amp * noise());
	}
	for (unsigned i = 0; i < 400u * RATE / 1000u; i++, n++)
		audio[n] = (int16_t)(noise_amp * noise());
	return n;
}

static char heard[200];
static size_t nheard;
static void collect(int nib, void *ctx)
{
	(void)ctx;
	heard[nheard++] = "0123456789ABCD*#"[nib];
	heard[nheard] = '\0';
}

static void decode(const char *digits, unsigned on, unsigned off, double amp, double noise_amp)
{
	k5sms_dtmf_t d;
	k5sms_dtmf_init(&d, RATE);
	size_t n = synth(digits, on, off, amp, noise_amp);
	nheard = 0;
	heard[0] = '\0';
	for (size_t i = 0; i < n; i += 160)
		k5sms_dtmf_feed(&d, &audio[i], n - i < 160 ? n - i : 160, collect, NULL);
}

static void test_packet(void)
{
	uint8_t p[K5SMS_PACKET], q[K5SMS_PACKET];
	k5sms_build(p, K5SMS_MSG, 0x42, "DL1ABC", "DF5LC", "Hallo", 5);
	CHECK(p[0] == 0x4D && p[1] == 0x53 && p[2] == 1 && p[3] == 0x42);
	CHECK(memcmp(&p[4], "DL1ABC ", 7) == 0 && memcmp(&p[11], "DF5LC  ", 7) == 0);
	CHECK(p[18] == 5 && memcmp(&p[19], "Hallo", 5) == 0);
	CHECK(k5sms_crc((const uint8_t *)"123456789", 9) == 0x29B1);	// CRC-16/CCITT-FALSE check value
	char dig[K5SMS_DIGITS_MAX + 1];
	size_t n = k5sms_digits(p, dig);
	CHECK(n == 2u * (24u + 2u));		// trailing zeros dropped: 19 + 5 bytes, then the CRC
	CHECK(strncmp(dig, "4D53", 4) == 0);
	uint8_t nib[K5SMS_DIGITS_MAX];
	for (size_t i = 0; i < n; i++)
		nib[i] = (uint8_t)k5sms_nibble(dig[i]);
	CHECK(k5sms_unpack(nib, n, q) && memcmp(p, q, sizeof(p)) == 0);
	CHECK(!k5sms_unpack(nib, n - 1, q));	// a lost digit
	nib[10] ^= 1u;
	CHECK(!k5sms_unpack(nib, n, q));	// a wrong one
	char call[8];
	CHECK(k5sms_call(call, &p[4]) && strcmp(call, "DL1ABC") == 0);
	CHECK(!k5sms_call(call, (const uint8_t *)"dl1abc "));
}

static void test_decoder(void)
{
	const char *all = "0123456789ABCD*#00112233";
	decode(all, 70, 60, 6000, 0);
	CHECK(strcmp(heard, all) == 0);
	decode(all, 50, 40, 6000, 0);		// the fastest speed
	CHECK(strcmp(heard, all) == 0);
	decode(all, 100, 100, 1500, 300);	// quiet, with noise
	CHECK(strcmp(heard, all) == 0);
	decode("", 70, 60, 6000, 4000);		// noise alone
	CHECK(nheard == 0);
}

// Two stations: what one sends goes to the other as audio
static char got_from[8], got_text[64];
static int got;
static void inbox(const char *from, const char *text, bool to_all, uint32_t now_ms)
{
	(void)to_all;
	(void)now_ms;
	snprintf(got_from, sizeof got_from, "%s", from);
	snprintf(got_text, sizeof got_text, "%s", text);
	got++;
}

static void air(const char *digits, uint32_t now)
{
	size_t n = synth(digits, K5SMS_TONE_MS, K5SMS_GAP_MS, 5000, 200);
	k5sms_rx_start(RATE);
	for (size_t i = 0; i < n; i += 64)
		k5sms_rx_audio(&audio[i], n - i < 64 ? n - i : 64, now);
}

static void test_engine(void)
{
	char dig[K5SMS_DIGITS_MAX + 1];
	k5sms_view_t v;
	// We receive a message for us: it reaches the inbox once, and an ack goes back
	k5sms_init(inbox);
	k5sms_tick("DF5LC-7", 1000);
	uint8_t p[K5SMS_PACKET];
	k5sms_build(p, K5SMS_MSG, 7, "DF5LC", "OK8LC", "Test 73", 7);
	k5sms_digits(p, dig);
	air(dig, 1000);
	CHECK(got == 1 && strcmp(got_from, "OK8LC") == 0 && strcmp(got_text, "Test 73") == 0);
	air(dig, 2000);				// the sender's repeat: answered, not stored again
	CHECK(got == 1);
	CHECK(k5sms_tx_pending(3000));
	size_t n = k5sms_tx_take(dig, 3000);
	CHECK(n > 0);
	uint8_t nib[K5SMS_DIGITS_MAX], q[K5SMS_PACKET];
	for (size_t i = 0; i < n; i++)
		nib[i] = (uint8_t)k5sms_nibble(dig[i]);
	CHECK(k5sms_unpack(nib, n, q) && q[2] == K5SMS_ACK && q[3] == 7 && memcmp(&q[4], "OK8LC  ", 7) == 0 &&
	      memcmp(&q[11], "DF5LC  ", 7) == 0);
	k5sms_tx_done(true, 3500);
	CHECK(!k5sms_tx_pending(4000));

	// We send: the message goes out, the ack ends it
	CHECK(k5sms_send("ok8lc-9", "Hallo K5"));
	CHECK(!k5sms_send("OK8LC", "second"));	// one at a time
	k5sms_tick("DF5LC", 5000);
	n = k5sms_tx_take(dig, 5000);
	CHECK(n > 0);
	for (size_t i = 0; i < n; i++)
		nib[i] = (uint8_t)k5sms_nibble(dig[i]);
	CHECK(k5sms_unpack(nib, n, q) && q[2] == K5SMS_MSG && memcmp(&q[4], "OK8LC  ", 7) == 0 && q[18] == 8);
	k5sms_tx_done(true, 9000);
	k5sms_get_view(&v);
	CHECK(v.state == K5SMS_WAITING && v.tries == 1);
	k5sms_build(p, K5SMS_ACK, q[3], "DF5LC", "OK8LC", NULL, 0);
	k5sms_digits(p, dig);
	air(dig, 12000);
	k5sms_get_view(&v);
	CHECK(v.state == K5SMS_DELIVERED);

	// No answer: three tries, then failed
	CHECK(k5sms_send("DL1ABC", "anyone"));
	uint32_t t = 20000;
	for (int i = 0; i < 3; i++) {
		k5sms_tick("DF5LC", t);
		CHECK(k5sms_tx_take(dig, t) > 0);
		k5sms_tx_done(true, t);
		t += K5SMS_ACK_WAIT_MS;
		k5sms_tick("DF5LC", t);
	}
	k5sms_get_view(&v);
	CHECK(v.state == K5SMS_FAILED && v.tries == 3);
	CHECK(!k5sms_send("X", "too short a callsign"));
}

int main(void)
{
	test_packet();
	test_decoder();
	test_engine();
	printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
	return fails ? 1 : 0;
}
