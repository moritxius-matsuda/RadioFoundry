// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// The FSK form of K5 SMS (docs/spec/k5sms.md, "FSK"): the 72-byte packet as direct FSK at 1200 chips/s, every byte
// Manchester coded into a 16-bit word (bit 1 = chips 1 0, bit 0 = chips 0 1, most significant bit first), behind an
// alternating preamble and the sync word 0xA559 (0xC2 Manchester coded) sent twice. The mallu handheld sends it from
// its FSK chip in raw mode, so how the chip puts a 16-bit word on the air (which byte first, which bit first) and
// which way it deviates are not fixed: the receiver tries all of them and reports the one that matched (a "variant"):
//   bit 0  low byte first, bit 1  least significant bit first, bit 2  inverted
// Manchester has no DC and almost nothing below 300 Hz, so it survives the high-pass and de-emphasis of an FM
// receiver's audio path, where plain NRZ FSK does not. The receiver decides every bit by comparing its two halves,
// which cancels what the filters leave of the baseline, and runs K5FSK_LANES clocks that sample the chips at
// different points: how far the filters move the best point is not known, and the packet's CRC picks the lane.
//
// Pure: no RTOS, no board.
#ifndef RFOUNDRY_K5FSK_H
#define RFOUNDRY_K5FSK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define K5FSK_BAUD		1200u
#define K5FSK_BYTES		72u		// the packet
#define K5FSK_SYNC		0xA559u		// sent twice: 0xC2 Manchester coded
#define K5FSK_PREAMBLE		24u		// bytes of 0xAA (chips 1 0 1 0 ...) we send ahead of the sync
#define K5FSK_PAYLOAD_CHIPS	(K5FSK_BYTES * 16u)
#define K5FSK_CHIPS		((K5FSK_PREAMBLE + 4u + 2u * K5FSK_BYTES + 2u) * 8u)	// a whole frame, 2 bytes tail
#define K5FSK_FRAME_BYTES	(K5FSK_CHIPS / 8u)
#define K5FSK_LANES		4u

#define K5FSK_V_LOWFIRST	0x01u
#define K5FSK_V_LSBFIRST	0x02u
#define K5FSK_V_INVERT		0x04u

// One 16-bit word as chips on the air (16 entries of 0 / 1) in a variant
void k5fsk_word_chips(uint16_t w, uint8_t variant, uint8_t *chips);
// The Manchester word of a byte
uint16_t k5fsk_manchester(uint8_t b);
// A packet as a frame of K5FSK_CHIPS chips, packed into out (K5FSK_FRAME_BYTES), chip i in bit (i & 7) of byte i / 8
void k5fsk_frame(const uint8_t *pkt, uint8_t variant, uint8_t *out);

// The receiver. Feed it the FM receiver's audio; it calls packet() with the 72 bytes of each frame it found and the
// variant they came in. packet() returns true for a good packet (magic and CRC): the other lanes then drop the same
// frame
typedef bool (*k5fsk_packet_fn)(const uint8_t *pkt, uint8_t variant, void *ctx);

typedef struct {
	uint32_t ph;		// chip clock phase, Q32: chip edges at 0.5 + this lane's offset, chips summed around 0
	bool armed;		// the chip in progress is still to be handed on
	int32_t acc;		// the current chip's sum and sample count
	uint16_t cnt;
	uint64_t hist;		// the last 64 hard chips, newest in bit 0
	uint64_t pd;		// the last 64 comparisons of neighboring chips (1 = the older one higher)
	int32_t prev;		// the last chip
	int8_t variant;		// -1 = hunting for the sync
	uint16_t n;		// payload chips so far
	uint8_t pairs[K5FSK_BYTES];	// per word, the 8 chip pair decisions in air order
} k5fsk_lane_t;

typedef struct {
	uint32_t step;		// chip clock step per sample, Q32
	int32_t lp;		// the 30 Hz low-pass that takes the baseline off, Q8
	int32_t a;		// its coefficient, Q16
	int32_t prevhp;		// the previous sample, baseline off
	bool last;		// its sign
	uint32_t sync[8];	// per variant, the sync's 16 pair decisions in the even bits (first pair highest)
	uint32_t frames;	// syncs found
	k5fsk_lane_t lane[K5FSK_LANES];
} k5fsk_rx_t;

void k5fsk_rx_init(k5fsk_rx_t *d, uint32_t rate_hz);
void k5fsk_rx_feed(k5fsk_rx_t *d, const int16_t *s, size_t n, k5fsk_packet_fn packet, void *ctx);
// A frame is coming in (after its sync)
bool k5fsk_rx_busy(const k5fsk_rx_t *d);

#endif
