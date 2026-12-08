// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// K5 SMS over DTMF (core/aprs/k5sms.c): packet layout and CRC, the digit form, the DTMF decoder on synthesized
// audio (speeds, levels, noise, repeated digits) and the engine's message / ack exchange between two stations; the
// FSK form (core/aprs/k5fsk.c) through a receiver's high-pass and de-emphasis
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aprs/k5sms.h"
#include "aprs/k5fsk.h"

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
static double col_gain = 1.0;	// the column tone's level against the row tone's (twist)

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
			audio[n] = (int16_t)(amp * (sin(2 * 3.14159265358979 * fr * i / RATE) +
						    col_gain * sin(2 * 3.14159265358979 * fc * i / RATE)) +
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

// One digit off is repaired: lost, counted twice or wrong, at the start, middle and end; two off are not
static void test_repair(void)
{
	uint8_t p[K5SMS_PACKET], q[K5SMS_PACKET];
	char d[K5SMS_DIGITS_MAX + 1];
	uint8_t nib[K5SMS_DIGITS_MAX + 2], t[K5SMS_DIGITS_MAX + 2];
	k5sms_build(p, K5SMS_MSG, 7, "DF5LC", "OK8LC", "repair me", 9);
	size_t n = k5sms_digits(p, d);
	for (size_t i = 0; i < n; i++)
		nib[i] = (uint8_t)k5sms_nibble(d[i]);
	CHECK(k5sms_unpack(nib, n, q) && memcmp(p, q, sizeof p) == 0);
	size_t at[3] = { 0, n / 2u, n - 1u };
	for (int j = 0; j < 3; j++) {
		size_t a = at[j];
		memcpy(t, nib, a);	// lost
		memcpy(&t[a], &nib[a + 1u], n - a - 1u);
		CHECK(!k5sms_unpack(t, n - 1u, q) && k5sms_repair(t, n - 1u, q) && memcmp(p, q, sizeof p) == 0);
		memcpy(t, nib, a + 1u);	// twice
		memcpy(&t[a + 1u], &nib[a], n - a);
		CHECK(k5sms_repair(t, n + 1u, q) && memcmp(p, q, sizeof p) == 0);
		memcpy(t, nib, n);	// wrong
		t[a] ^= 5u;
		CHECK(k5sms_repair(t, n, q) && memcmp(p, q, sizeof p) == 0);
	}
	memcpy(t, nib, n);
	t[3] ^= 1u;
	t[n - 4u] ^= 2u;
	CHECK(!k5sms_repair(t, n, q));
	CHECK(!k5sms_repair(nib, 5, q));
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
	// What an FM receiver makes of a handheld's tones: the column tone 10 dB below the row tone (de-emphasis of tones
	// sent without pre-emphasis takes about 7 dB more off 1633 Hz than off 697 Hz), or 6 dB above it, at the fastest
	// speed and with noise. The old 9 dB limit lost most digits of the first two
	col_gain = 0.32;
	decode(all, 50, 40, 6000, 600);
	CHECK(strcmp(heard, all) == 0);
	col_gain = 0.3;
	decode(all, 70, 60, 2500, 500);
	CHECK(strcmp(heard, all) == 0);
	col_gain = 2.0;
	decode(all, 50, 40, 3000, 500);
	CHECK(strcmp(heard, all) == 0);
	col_gain = 1.0;
	// loud noise alone, and a single row or column tone with noise, give nothing
	decode("", 70, 60, 6000, 6000);
	CHECK(nheard == 0);
	for (int t = 0; t < 8; t++) {
		double f = t < 4 ? ROW[t] : COL[t - 4];
		k5sms_dtmf_t d;
		k5sms_dtmf_init(&d, RATE);
		for (size_t i = 0; i < RATE * 2u; i++)
			audio[i] = (int16_t)(8000.0 * sin(2 * 3.14159265358979 * f * i / RATE) + 1500.0 * noise());
		nheard = 0;
		for (size_t i = 0; i < RATE * 2u; i += 160)
			k5sms_dtmf_feed(&d, &audio[i], 160, collect, NULL);
		CHECK(nheard == 0);
	}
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

// --- FSK (core/aprs/k5fsk.c) ---

#define FX_HP		1u	// the receiver's sub-audio high-pass: 2nd order at 300 Hz
#define FX_HP4		2u	// the same twice (4th order)
#define FX_DEEMPH	4u	// de-emphasis: 1st order low-pass at 300 Hz

// One 2nd-order Butterworth high-pass section (bilinear)
typedef struct {
	double b0, b1, b2, a1, a2, x1, x2, y1, y2;
} biquad_t;

static void hp_init(biquad_t *q, double fc)
{
	double w = tan(3.14159265358979 * fc / RATE), k = 1.0 / (1.0 + sqrt(2.0) * w + w * w);
	memset(q, 0, sizeof(*q));
	q->b0 = k;
	q->b1 = -2.0 * k;
	q->b2 = k;
	q->a1 = 2.0 * (w * w - 1.0) * k;
	q->a2 = (1.0 - sqrt(2.0) * w + w * w) * k;
}

static double hp_run(biquad_t *q, double x)
{
	double y = q->b0 * x + q->b1 * q->x1 + q->b2 * q->x2 - q->a1 * q->y1 - q->a2 * q->y2;
	q->x2 = q->x1;
	q->x1 = x;
	q->y2 = q->y1;
	q->y1 = y;
	return y;
}

// A frame (from chip `from` on) as received audio: NRZ at baud, smoothed by the sender (1.5 kHz), noise of
// noise_amp (relative to the deviation) at the discriminator, the receiver's filters fx, its 3 kHz low-pass; a lead
// and tail of noise only
static size_t fsk_audio(const uint8_t *frame, unsigned from, double baud, unsigned fx, double noise_amp)
{
	biquad_t h1, h2;
	hp_init(&h1, 300.0);
	hp_init(&h2, 300.0);
	const double pi = 3.14159265358979;
	double tx = 0, de = 0, lp = 0, a_tx = 1.0 - exp(-2.0 * pi * 1500.0 / RATE), a_de = 1.0 - exp(-2.0 * pi * 300.0 / RATE),
	       a_lp = 1.0 - exp(-2.0 * pi * 3000.0 / RATE);
	size_t n = 0, lead = RATE / 4u, chips = K5FSK_CHIPS - from;
	size_t len = lead + (size_t)((double)chips * RATE / baud) + RATE / 4u;
	for (size_t i = 0; i < len && i < sizeof audio / sizeof audio[0]; i++) {
		double x = 0;
		if (i >= lead) {
			size_t c = (size_t)((double)(i - lead) * baud / RATE);
			if (c < chips) {
				unsigned at = from + (unsigned)c;
				x = ((frame[at >> 3] >> (at & 7u)) & 1u) ? 1.0 : -1.0;
			}
		}
		tx += (x - tx) * a_tx;
		double y = tx + 1.7 * noise_amp * noise();
		if (fx & (FX_HP | FX_HP4))
			y = hp_run(&h1, y);
		if (fx & FX_HP4)
			y = hp_run(&h2, y);
		if (fx & FX_DEEMPH) {
			de += (y - de) * a_de;
			y = de * 4.0;	// the receiver's gain makes up for it
		}
		lp += (y - lp) * a_lp;
		audio[n++] = (int16_t)(lp * 6000.0);
	}
	return n;
}

static uint8_t fsk_got[K5FSK_BYTES], fsk_var;
static int fsk_n;
static bool fsk_packet(const uint8_t *p, uint8_t variant, void *ctx)
{
	(void)ctx;
	uint16_t crc = (uint16_t)(p[70] | p[71] << 8);
	if (p[0] != (K5SMS_MAGIC & 0xFFu) || p[1] != (K5SMS_MAGIC >> 8) || k5sms_crc(p, K5SMS_DATA) != crc)
		return false;
	memcpy(fsk_got, p, K5FSK_BYTES);
	fsk_var = variant;
	fsk_n++;
	return true;
}

static k5fsk_rx_t fsk_rx;

// The packet through the air in a variant; true when exactly it came out once, in that byte / bit order (which way
// round the audio is depends on the filters as much as on the sender)
static bool fsk_through(const uint8_t *p, uint8_t variant, unsigned from, double baud, unsigned fx, double noise_amp)
{
	static uint8_t frame[K5FSK_FRAME_BYTES];
	k5fsk_frame(p, variant, frame);
	size_t n = fsk_audio(frame, from, baud, fx, noise_amp);
	k5fsk_rx_init(&fsk_rx, RATE);
	fsk_n = 0;
	for (size_t i = 0; i < n; i += 64)
		k5fsk_rx_feed(&fsk_rx, &audio[i], n - i < 64 ? n - i : 64, fsk_packet, NULL);
	return fsk_n == 1 && (fsk_var & 3u) == (variant & 3u) && memcmp(fsk_got, p, K5FSK_BYTES) == 0;
}

static void test_fsk(void)
{
	// Manchester: 1 = chips 1 0, most significant bit first
	CHECK(k5fsk_manchester(0x00) == 0x5555u && k5fsk_manchester(0xFF) == 0xAAAAu && k5fsk_manchester(0x80) == 0x9555u);
	uint8_t c[16];
	CHECK(k5fsk_manchester(0xC2) == K5FSK_SYNC);
	k5fsk_word_chips(0x8001u, 0, c);
	CHECK(c[0] == 1 && c[1] == 0 && c[15] == 1);
	k5fsk_word_chips(0x8001u, K5FSK_V_LOWFIRST, c);
	CHECK(c[7] == 1 && c[8] == 1 && c[0] == 0);
	k5fsk_word_chips(0x8001u, K5FSK_V_LSBFIRST | K5FSK_V_INVERT, c);
	CHECK(c[7] == 0 && c[8] == 0 && c[15] == 1 && c[0] == 1);
	// the sync's pair decisions differ in at least 4 of 16 between variants: with 1 allowed wrong, none is taken for
	// another
	k5fsk_rx_init(&fsk_rx, RATE);
	int dmin = 32;
	for (int a = 0; a < 8; a++)
		for (int b = a + 1; b < 8; b++) {
			int d = __builtin_popcount((fsk_rx.sync[a] ^ fsk_rx.sync[b]) & 0x55555555u);
			dmin = d < dmin ? d : dmin;
		}
	CHECK(dmin >= 4);
	printf("fsk: sync distance %d\n", dmin);

	uint8_t p[K5SMS_PACKET];
	k5sms_build(p, K5SMS_MSG, 0x42, "DF5LC", "OK8LC", "FSK from the K5 73", 18);
	// every byte / bit order and polarity, clean
	for (uint8_t v = 0; v < 8u; v++)
		CHECK(fsk_through(p, v, 0, 1200.0, 0, 0.05));
	// the receiver's audio path: high-pass and de-emphasis, noise, the handheld's short preamble (7 bytes), a clock
	// 0.4 % off
	unsigned short_pre = (K5FSK_PREAMBLE - 7u) * 8u;
	CHECK(fsk_through(p, 0, 0, 1200.0, FX_HP | FX_DEEMPH, 0.3));
	CHECK(fsk_through(p, 3, short_pre, 1200.0, FX_HP4 | FX_DEEMPH, 0.3));
	CHECK(fsk_through(p, 5, short_pre, 1205.0, FX_HP | FX_DEEMPH, 0.3));
	CHECK(fsk_through(p, 6, short_pre, 1195.0, FX_HP4, 0.3));
	CHECK(fsk_through(p, 2, short_pre, 1200.0, FX_HP | FX_DEEMPH, 0.4));
	CHECK(fsk_through(p, 4, short_pre, 1200.0, FX_DEEMPH, 0.3));
	CHECK(fsk_through(p, 1, short_pre, 1190.0, FX_DEEMPH, 0.3));
	CHECK(fsk_through(p, 7, short_pre, 1210.0, FX_HP4 | FX_DEEMPH, 0.3));
	// noise alone gives no packet
	k5fsk_rx_init(&fsk_rx, RATE);
	fsk_n = 0;
	for (size_t i = 0; i < RATE * 20u; i++)
		audio[i] = (int16_t)(3000.0 * noise());
	for (size_t i = 0; i < RATE * 20u; i += 64)
		k5fsk_rx_feed(&fsk_rx, &audio[i], 64, fsk_packet, NULL);
	CHECK(fsk_n == 0);
	printf("fsk: %u false syncs in 20 s of noise\n", (unsigned)fsk_rx.frames);

	// The engine: a message as FSK reaches the inbox, and the order it came in is the one we send with
	k5sms_init(inbox);
	got = 0;
	k5sms_set_opts(0);
	k5sms_tick("DF5LC", 1000);
	k5sms_build(p, K5SMS_MSG, 9, "DF5LC", "OK8LC", "per FSK", 7);
	static uint8_t frame[K5FSK_FRAME_BYTES];
	k5fsk_frame(p, K5FSK_V_LOWFIRST | K5FSK_V_LSBFIRST | K5FSK_V_INVERT, frame);
	size_t n = fsk_audio(frame, short_pre, 1200.0, FX_HP | FX_DEEMPH, 0.2);
	k5sms_rx_start(RATE);
	for (size_t i = 0; i < n; i += 64)
		k5sms_rx_audio(&audio[i], n - i < 64 ? n - i : 64, 1000);
	CHECK(got == 1 && strcmp(got_from, "OK8LC") == 0 && strcmp(got_text, "per FSK") == 0);
	k5sms_view_t v;
	k5sms_get_view(&v);
	CHECK(v.rx_fsk == 1 && (v.fsk_variant & 3u) == 3u);
	CHECK(k5sms_fsk_variant() == (K5FSK_V_LOWFIRST | K5FSK_V_LSBFIRST));	// not inverted until a try goes unanswered
	// the ack goes out as an FSK frame in that order and decodes
	CHECK(k5sms_tx_pending(2000));
	CHECK(k5sms_tx_take_fsk(frame, 2000) == K5FSK_CHIPS);
	k5sms_tx_done(true, 3500);
	n = fsk_audio(frame, 0, 1200.0, FX_HP, 0.1);
	k5fsk_rx_init(&fsk_rx, RATE);
	fsk_n = 0;
	for (size_t i = 0; i < n; i += 64)
		k5fsk_rx_feed(&fsk_rx, &audio[i], n - i < 64 ? n - i : 64, fsk_packet, NULL);
	CHECK(fsk_n == 1 && (fsk_var & 3u) == 3u && fsk_got[2] == K5SMS_ACK && fsk_got[3] == 9 &&
	      memcmp(&fsk_got[4], "OK8LC  ", 7) == 0);
	// mallu FSK is the default form, DTMF only when set
	CHECK(k5sms_fsk());
	k5sms_set_opts(K5SMS_OPT_DTMF);
	CHECK(!k5sms_fsk());
	k5sms_set_opts(0);

	// Our polarity follows the answers: a try without an ACK turns it over, an ACK keeps it from then on
	k5sms_init(inbox);
	k5sms_set_opts(0);
	uint32_t t = 10000;
	k5sms_tick("DF5LC", t);
	CHECK(k5sms_send("OK8LC", "polarity"));
	k5sms_tick("DF5LC", t);
	CHECK(k5sms_tx_pending(t) && k5sms_tx_take_fsk(frame, t) == K5FSK_CHIPS);
	CHECK((k5sms_fsk_variant() & K5FSK_V_INVERT) == 0u);
	k5sms_tx_done(true, t += 1000);
	k5sms_tick("DF5LC", t += K5SMS_ACK_WAIT_MS);		// no answer
	CHECK((k5sms_fsk_variant() & K5FSK_V_INVERT) != 0u);
	CHECK(k5sms_tx_pending(t) && k5sms_tx_take_fsk(frame, t) == K5FSK_CHIPS);
	k5sms_tx_done(true, t += 1000);
	k5sms_view_t vw;
	// the ACK for that try: the inverted polarity stays, also after the next unanswered message
	uint8_t sent[K5SMS_PACKET];
	k5fsk_rx_init(&fsk_rx, RATE);
	n = fsk_audio(frame, 0, 1200.0, 0, 0.0);
	fsk_n = 0;
	for (size_t i = 0; i < n; i += 64)
		k5fsk_rx_feed(&fsk_rx, &audio[i], n - i < 64 ? n - i : 64, fsk_packet, NULL);
	CHECK(fsk_n == 1);
	memcpy(sent, fsk_got, sizeof sent);
	k5sms_build(p, K5SMS_ACK, sent[3], "DF5LC", "OK8LC", "", 0);
	k5fsk_frame(p, 0, frame);
	n = fsk_audio(frame, 0, 1200.0, 0, 0.0);
	k5sms_rx_start(RATE);
	for (size_t i = 0; i < n; i += 64)
		k5sms_rx_audio(&audio[i], n - i < 64 ? n - i : 64, t);
	k5sms_get_view(&vw);
	CHECK(vw.state == K5SMS_DELIVERED);
	CHECK((k5sms_fsk_variant() & K5FSK_V_INVERT) != 0u);
	CHECK(k5sms_send("OK8LC", "again"));
	k5sms_tick("DF5LC", t += 3000);
	CHECK(k5sms_tx_pending(t) && k5sms_tx_take_fsk(frame, t) == K5FSK_CHIPS);
	k5sms_tx_done(true, t += 1000);
	k5sms_tick("DF5LC", t += K5SMS_ACK_WAIT_MS);
	CHECK((k5sms_fsk_variant() & K5FSK_V_INVERT) != 0u);

	// Before we heard a frame, unanswered tries walk through all 8 variants: polarity, then the next order
	k5sms_init(inbox);
	k5sms_set_opts(0);
	k5sms_tick("DF5LC", t += 1000);
	bool seen[8] = { false };
	for (int msg = 0; msg < 3; msg++) {
		CHECK(k5sms_send("OK8LC", "walk"));
		for (unsigned try = 0; try < K5SMS_TRIES; try++) {
			k5sms_tick("DF5LC", t += 3000);
			CHECK(k5sms_tx_pending(t) && k5sms_tx_take_fsk(frame, t) == K5FSK_CHIPS);
			seen[k5sms_fsk_variant() & 7u] = true;
			k5sms_tx_done(true, t += 1000);
			k5sms_tick("DF5LC", t += K5SMS_ACK_WAIT_MS);
		}
	}
	for (int i = 0; i < 8; i++)
		CHECK(seen[i]);
	// A bench sweep fixes the variant; 0xFF hands it back to the search
	uint8_t found = k5sms_fsk_variant();
	k5sms_test_variant(5);
	CHECK(k5sms_fsk_variant() == 5u);
	k5sms_test_variant(0xFF);
	CHECK(k5sms_fsk_variant() == found);
}

int main(void)
{
	test_packet();
	test_repair();
	test_decoder();
	test_engine();
	test_mallu();
	test_fsk();
	printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
	return fails ? 1 : 0;
}
