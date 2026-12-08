// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// Short messages in the DTMF form of the mallu handheld firmware ("K5 SMS", docs/spec/k5sms.md): a 72-byte packet
// sent as DTMF digits, one per nibble, on the user's FM channel. Works through any FM repeater and with every radio
// that decodes DTMF; the mallu firmware speaks it with "Data Mode = DTMF ALL" (or DTMF on repeater channels).
//
// Packet (little endian): magic 0x534D, type, id, to[7], from[7] (space padded), len, text[51], CRC-16/CCITT
// (poly 0x1021, init 0xFFFF, MSB first) over the first 70 bytes. On the air: the 70 data bytes without their
// trailing zero bytes, then the two CRC bytes; every byte high nibble first; nibble 0-9 = '0'-'9', 10-13 = 'A'-'D',
// 14 = '*', 15 = '#'. A pause of 250 ms ends the packet.
//
// Pure: no RTOS, no board. The radio task runs the engine (k5sms_tick, k5sms_rx_audio, k5sms_tx_take/done); the UI
// queues a message with k5sms_send (any task: a one-slot hand-off).
#ifndef RFOUNDRY_K5SMS_H
#define RFOUNDRY_K5SMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "aprs/k5fsk.h"

#define K5SMS_PACKET		72u
#define K5SMS_DATA		70u
#define K5SMS_CALL_LEN		7u
#define K5SMS_TEXT_MAX		49u	// what the mallu firmware takes in a message
#define K5SMS_MAGIC		0x534Du
#define K5SMS_DIGITS_MAX	(2u * K5SMS_PACKET)

#define K5SMS_TONE_MS		70u	// the mallu firmware's "normal" DTMF speed
#define K5SMS_GAP_MS		60u
#define K5SMS_KEYUP_MS		400u	// carrier before the first digit (a repeater opens, CTCSS settles)
#define K5SMS_TAIL_MS		300u	// carrier after the last digit: the receiver sees the end of the packet
#define K5SMS_END_MS		250u	// a pause this long ends a received packet
#define K5SMS_ACK_WAIT_MS	20000u	// an ack's own packet takes up to ~8 s at the slowest speed
#define K5SMS_TRIES		3u
#define K5SMS_ACK_DELAY_MS	300u
#define K5SMS_PATH_HEAD		15u	// PATH text: VIA1[7], VIA2[7] (spaces = none), hop (0 = from the writer), then the text
#define K5SMS_FSK_DEV_HZ	2400u	// FSK deviation either way
#define K5SMS_FSK_HOLD_MS	1300u	// how long a frame takes on the air (1392 chips at 1200 Bd), a bit more
#define K5SMS_NET_PARTS		20u	// the most parts of an Internet answer we take

// Options (Settings > APRS > K5 SMS: settings_t.k5_flags)
#define K5SMS_OPT_SPEED		0x03u	// DTMF speed: 0 normal 70/60 ms, 1 fast 50/40 ms, 2 slow 100/100 ms
#define K5SMS_OPT_DIGI		0x04u	// pass PATH packets on that name us as the next digipeater
#define K5SMS_OPT_OTHERS	0x08u	// show messages for other stations too (">CALL text")
#define K5SMS_OPT_FSK		0x10u	// send as FSK (k5fsk.h) instead of DTMF; both are always received
#define K5SMS_OPT_FSKINV	0x20u	// FSK sent with the deviation the other way round
#define K5SMS_OPT_FSKORDER	0xC0u	// FSK byte / bit order to start with (K5FSK_V_LOWFIRST / LSBFIRST, << 6)
#define K5SMS_FSK_NONE		0xFFu

enum {
	K5SMS_MSG = 1, K5SMS_ACK = 2, K5SMS_NET = 3, K5SMS_NAK = 4, K5SMS_NETB = 5, K5SMS_NETBL = 6, K5SMS_NETACK = 7,
	K5SMS_PATH = 8, K5SMS_TEST = 9,
};

// The packet layer
uint16_t k5sms_crc(const uint8_t *data, size_t n);
// A packet into pkt (72 bytes, CRC set). to / from: callsigns, up to 7 characters
void k5sms_build(uint8_t *pkt, uint8_t type, uint8_t id, const char *to, const char *from, const char *text,
		 size_t len);
// The DTMF digits of a packet into out (K5SMS_DIGITS_MAX + 1 bytes, NUL-terminated); returns how many
size_t k5sms_digits(const uint8_t *pkt, char *out);
// Received nibbles back into a packet; false when the count is wrong or the magic or CRC don't match
bool k5sms_unpack(const uint8_t *nib, size_t n, uint8_t *pkt);
// A packet one DTMF digit off: one lost, one counted twice or one heard wrong. Tries every such change until magic
// and CRC agree (at most about 2300 CRCs); false when none does
bool k5sms_repair(const uint8_t *nib, size_t n, uint8_t *pkt);
// A digit's nibble, -1 for anything else
int k5sms_nibble(char digit);
// A padded callsign field back into text; false when it holds anything but A-Z, 0-9 and '/'
bool k5sms_call(char *out, const uint8_t *field);

// The DTMF decoder: 12.5 ms Goertzel blocks; a digit counts after two blocks agree and ends at a block without it
typedef struct {
	int32_t coef[8];	// 2 cos(2 pi f / rate), Q14
	int32_t s1[8], s2[8];
	uint64_t energy;
	uint16_t n, block;
	int8_t last, held;
	uint8_t agree;
	uint32_t quiet;		// samples since the last block with a digit
	uint32_t rate;
} k5sms_dtmf_t;
void k5sms_dtmf_init(k5sms_dtmf_t *d, uint32_t rate_hz);
// One block's verdict: the digit (0-15 as a nibble) or -1
int k5sms_dtmf_block(k5sms_dtmf_t *d);
// Samples in; calls digit(nibble) for each new digit
void k5sms_dtmf_feed(k5sms_dtmf_t *d, const int16_t *s, size_t n, void (*digit)(int nibble, void *ctx), void *ctx);

// The engine
typedef enum { K5SMS_IDLE, K5SMS_SENDING, K5SMS_WAITING, K5SMS_DELIVERED, K5SMS_FAILED } k5sms_state_t;

typedef struct {
	k5sms_state_t state;
	uint8_t tries;
	char to[K5SMS_CALL_LEN + 1];
	uint32_t rx_packets, rx_bad, rx_msgs, tx_packets;
	uint32_t rx_fixed;	// DTMF packets taken after k5sms_repair
	uint32_t rx_fsk;	// good packets that came as FSK
	uint8_t fsk_variant;	// the K5FSK_V_* of the last, K5SMS_FSK_NONE = none yet
} k5sms_view_t;

// A message for us (or ALL) arrived: from, the text (NUL-terminated), to_all. Over digipeaters the text starts with
// "[VIA1,VIA2] ", through a relay with "[RELAY] " (from is the writer), for another station (K5SMS_OPT_OTHERS) with
// ">CALL ", and an Internet answer comes as one message per part, "(i/n) text"
typedef void (*k5sms_inbox_fn)(const char *from, const char *text, bool to_all, uint32_t now_ms);

void k5sms_init(k5sms_inbox_fn inbox);
void k5sms_set_opts(uint8_t opts);
// The DTMF timing of the speed set: tone and pause in ms
uint32_t k5sms_tone_ms(void);
uint32_t k5sms_gap_ms(void);
// "[VIA1] text" or "[VIA1,VIA2] text": the digipeaters into v1 / v2 (upper case, "" = none); returns where the text
// starts, 0 when the text has no path
size_t k5sms_parse_path(const char *text, char v1[K5SMS_CALL_LEN + 1], char v2[K5SMS_CALL_LEN + 1]);
// Any task: queue a message (one at a time). False while one is under way or the callsign or text is unusable.
// A text starting with "[VIA1] " or "[VIA1,VIA2] " goes over those digipeaters (a PATH packet)
bool k5sms_send(const char *to, const char *text);
void k5sms_get_view(k5sms_view_t *v);
// Radio task: our callsign (without SSID, "" = none: nothing is sent and nothing is for us)
void k5sms_tick(const char *me, uint32_t now_ms);
// Radio task: received FM audio while listening
void k5sms_rx_start(uint32_t rate_hz);
void k5sms_rx_audio(const int16_t *s, size_t n, uint32_t now_ms);
void k5sms_rx_stop(void);
// Radio task: a packet waits to go out now (digits into out, K5SMS_DIGITS_MAX + 1); the radio core keys the channel,
// sends them and reports with k5sms_tx_done
bool k5sms_tx_pending(uint32_t now_ms);
size_t k5sms_tx_take(char *out, uint32_t now_ms);
// The same as an FSK frame (k5fsk.h): K5FSK_FRAME_BYTES into frame, returns the chips (K5FSK_CHIPS) or 0. The core
// sends it at K5FSK_BAUD and reports with k5sms_tx_done
size_t k5sms_tx_take_fsk(uint8_t *frame, uint32_t now_ms);
// FSK is the form to send in (K5SMS_OPT_FSK); the K5FSK_V_* variant it goes out in
bool k5sms_fsk(void);
uint8_t k5sms_fsk_variant(void);
void k5sms_tx_done(bool sent, uint32_t now_ms);

#endif
