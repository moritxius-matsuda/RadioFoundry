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

// What the engine sends now, as a packet
static bool take(uint32_t now, uint8_t *q)
{
	char dig[K5SMS_DIGITS_MAX + 1];
	uint8_t nib[K5SMS_DIGITS_MAX];
	size_t n = k5sms_tx_take(dig, now);
	for (size_t i = 0; i < n; i++)
		nib[i] = (uint8_t)k5sms_nibble(dig[i]);
	return n != 0 && k5sms_unpack(nib, n, q);
}

static void hear(const uint8_t *p, uint32_t now)
{
	char dig[K5SMS_DIGITS_MAX + 1];
	k5sms_digits(p, dig);
	air(dig, now);
}

// A PATH packet's text: VIA1, VIA2, hop, then the message
static size_t path_text(char *t, const char *v1, const char *v2, uint8_t hop, const char *msg)
{
	memset(t, ' ', 14);
	memcpy(t, v1, strlen(v1));
	memcpy(&t[7], v2, strlen(v2));
	t[14] = (char)hop;
	memcpy(&t[15], msg, strlen(msg));
	return 15u + strlen(msg);
}

static void test_mallu(void)
{
	uint8_t p[K5SMS_PACKET], q[K5SMS_PACKET];
	char t[51], v1[8], v2[8];
	k5sms_view_t v;

	// "[VIA1,VIA2] text"
	CHECK(k5sms_parse_path("[db0abc,DB0XYZ] hi", v1, v2) == 16 && strcmp(v1, "DB0ABC") == 0 &&
	      strcmp(v2, "DB0XYZ") == 0);
	CHECK(k5sms_parse_path("[DB0ABC] hi", v1, v2) == 9 && strcmp(v1, "DB0ABC") == 0 && v2[0] == '\0');
	CHECK(k5sms_parse_path("[DB0ABC]hi", v1, v2) == 0 && v1[0] == '\0');
	CHECK(k5sms_parse_path("[X] hi", v1, v2) == 0);
	CHECK(k5sms_parse_path("plain", v1, v2) == 0);

	// Speeds
	k5sms_init(inbox);
	CHECK(k5sms_tone_ms() == 70 && k5sms_gap_ms() == 60);
	k5sms_set_opts(1);
	CHECK(k5sms_tone_ms() == 50 && k5sms_gap_ms() == 40);
	k5sms_set_opts(2);
	CHECK(k5sms_tone_ms() == 100 && k5sms_gap_ms() == 100);
	k5sms_set_opts(0);

	// We send over a digipeater: a PATH packet, answered by the digipeater
	got = 0;
	k5sms_tick("DF5LC", 1000);
	CHECK(k5sms_send("OK8LC", "[DB0ABC] via digi"));
	k5sms_tick("DF5LC", 1000);
	CHECK(take(1000, q) && q[2] == K5SMS_PATH && memcmp(&q[4], "OK8LC  ", 7) == 0 &&
	      memcmp(&q[19], "DB0ABC        ", 14) == 0 && q[33] == 0 && q[18] == 15 + 8 &&
	      memcmp(&q[34], "via digi", 8) == 0);
	k5sms_tx_done(true, 2000);
	k5sms_build(p, K5SMS_ACK, q[3], "DF5LC", "OK8LC", NULL, 0);	// the receiver's answer doesn't count
	hear(p, 3000);
	k5sms_get_view(&v);
	CHECK(v.state == K5SMS_WAITING);
	k5sms_build(p, K5SMS_ACK, q[3], "DF5LC", "DB0ABC", NULL, 0);
	hear(p, 4000);
	k5sms_get_view(&v);
	CHECK(v.state == K5SMS_DELIVERED);

	// A PATH packet that reached us: answered to the last digipeater, shown as "[A,B] text" from the writer
	path_text(t, "DB0ABC", "DB0XYZ", 2, "over two");
	k5sms_build(p, K5SMS_PATH, 0x31, "DF5LC", "OK8LC", t, 15 + 8);
	hear(p, 10000);
	CHECK(got == 1 && strcmp(got_from, "OK8LC") == 0 && strcmp(got_text, "[DB0ABC,DB0XYZ] over two") == 0);
	CHECK(take(11000, q) && q[2] == K5SMS_ACK && q[3] == 0x31 && memcmp(&q[4], "DB0XYZ ", 7) == 0);
	k5sms_tx_done(true, 11000);

	// We are the digipeater: not without the option ...
	path_text(t, "DF5LC", "", 0, "pass me");
	k5sms_build(p, K5SMS_PATH, 0x44, "DL1ABC", "OK8LC", t, 15 + 7);
	hear(p, 20000);
	CHECK(!k5sms_tx_pending(21000));
	// ... with it: our answer to the writer, then the packet on to the receiver with hop 1, the writer kept
	k5sms_set_opts(K5SMS_OPT_DIGI);
	hear(p, 22000);
	CHECK(take(23000, q) && q[2] == K5SMS_ACK && memcmp(&q[4], "OK8LC  ", 7) == 0);
	k5sms_tx_done(true, 23000);
	CHECK(take(24000, q) && q[2] == K5SMS_PATH && q[3] == 0x44 && memcmp(&q[4], "DL1ABC ", 7) == 0 &&
	      memcmp(&q[11], "OK8LC  ", 7) == 0 && q[33] == 1);
	k5sms_tx_done(true, 24000);
	k5sms_build(p, K5SMS_ACK, 0x44, "DF5LC", "DL1ABC", NULL, 0);
	hear(p, 26000);
	k5sms_get_view(&v);
	CHECK(v.state == K5SMS_DELIVERED);	// the user's last message: a digipeated one doesn't change it
	CHECK(got == 1);
	k5sms_set_opts(0);

	// An Internet answer: NET parts, each answered and shown once as "(i/n) text"
	t[0] = 1;
	t[1] = 2;
	memcpy(&t[2], "second", 6);
	k5sms_build(p, K5SMS_NET, 0x50, "DF5LC", "DB0GW", t, 8);
	hear(p, 30000);
	CHECK(got == 2 && strcmp(got_from, "DB0GW") == 0 && strcmp(got_text, "(2/2) second") == 0);
	CHECK(take(31000, q) && q[2] == K5SMS_ACK && q[3] == 0x50);
	k5sms_tx_done(true, 31000);
	hear(p, 32000);			// a repeat: answered again, not shown again
	CHECK(got == 2 && take(33000, q) && q[2] == K5SMS_ACK);
	k5sms_tx_done(true, 33000);
	// A burst: NETB parts, then the last one, NETBL; one NETACK with the mask of all parts we have
	t[0] = 0;
	memcpy(&t[2], "first", 5);
	k5sms_build(p, K5SMS_NETB, 0x51, "DF5LC", "DB0GW", t, 7);
	hear(p, 40000);
	CHECK(got == 3 && strcmp(got_text, "(1/2) first") == 0);
	CHECK(!k5sms_tx_pending(40500));	// the rest of the burst comes first
	t[0] = 1;
	k5sms_build(p, K5SMS_NETBL, 0x51, "DF5LC", "DB0GW", t, 7);
	hear(p, 41000);
	CHECK(got == 3);			// had part 2 already
	CHECK(take(41500, q) && q[2] == K5SMS_NETACK && q[3] == 0x51 && q[18] == 4 && q[19] == 3 && q[20] == 0);
	k5sms_tx_done(true, 41500);

	// Through a relay: "<WRITER text" for us shows the writer, the relay in front
	k5sms_build(p, K5SMS_MSG, 0x60, "DF5LC", "DB0GW", "<DL1ABC hello there", 19);
	hear(p, 50000);
	CHECK(got == 4 && strcmp(got_from, "DL1ABC") == 0 && strcmp(got_text, "[DB0GW] hello there") == 0);
	CHECK(take(51000, q) && q[2] == K5SMS_ACK && memcmp(&q[4], "DB0GW  ", 7) == 0);
	k5sms_tx_done(true, 51000);

	// Messages for others: only with the option, as ">CALL text", never answered
	k5sms_build(p, K5SMS_MSG, 0x61, "DL1ABC", "OK8LC", "not yours", 9);
	hear(p, 60000);
	CHECK(got == 4);
	k5sms_set_opts(K5SMS_OPT_OTHERS);
	k5sms_build(p, K5SMS_MSG, 0x62, "DL1ABC", "OK8LC", "not yours", 9);
	hear(p, 61000);
	CHECK(got == 5 && strcmp(got_text, ">DL1ABC not yours") == 0);
	CHECK(!k5sms_tx_pending(62000));
	k5sms_set_opts(0);
}

int main(void)
{
	test_packet();
	test_decoder();
	test_engine();
	test_mallu();
	printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
	return fails ? 1 : 0;
}
