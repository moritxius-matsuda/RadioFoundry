// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// The FSK form of K5 SMS (docs/spec/k5sms.md, "FSK"): the 72-byte packet as direct FSK at 1200 chips/s, every byte
// Manchester coded into a 16-bit word (bit 1 = chips 1 0, bit 0 = chips 0 1, most significant bit first), behind an
// alternating preamble and the sync words 0x1ACF 0x1ACF. The mallu handheld sends it from its FSK chip in raw mode,
// so how the chip puts a 16-bit word on the air (which byte first, which bit first) and which way it deviates are
// not fixed: the receiver tries all of them and reports the one that matched (a "variant"):
//   bit 0  low byte first, bit 1  least significant bit first, bit 2  inverted
// Manchester has no DC and almost nothing below 300 Hz, so it survives the high-pass and de-emphasis of an FM
// receiver's audio path, where plain NRZ FSK does not.
//
// Pure: no RTOS, no board.
#ifndef RFOUNDRY_K5FSK_H
#define RFOUNDRY_K5FSK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define K5FSK_BAUD		1200u
#define K5FSK_BYTES		72u		// the packet
#define K5FSK_SYNC		0x1ACFu		// sent twice
#define K5FSK_PREAMBLE		24u		// bytes of 0xAA (chips 1 0 1 0 ...) we send ahead of the sync
#define K5FSK_PAYLOAD_CHIPS	(K5FSK_BYTES * 16u)
#define K5FSK_CHIPS		((K5FSK_PREAMBLE + 4u + 2u * K5FSK_BYTES + 2u) * 8u)	// a whole frame, 2 bytes tail
#define K5FSK_FRAME_BYTES	(K5FSK_CHIPS / 8u)

#define K5FSK_V_LOWFIRST	0x01u
#define K5FSK_V_LSBFIRST	0x02u
#define K5FSK_V_INVERT		0x04u

// One 16-bit word as chips on the air (16 entries of 0 / 1) in a variant
void k5fsk_word_chips(uint16_t w, uint8_t variant, uint8_t *chips);
// The Manchester word of a byte
uint16_t k5fsk_manchester(uint8_t b);
// A packet as a frame of K5FSK_CHIPS chips, packed into out (K5FSK_FRAME_BYTES), chip i in bit (i & 7) of byte i / 8
void k5fsk_frame(const uint8_t *pkt, uint8_t variant, uint8_t *out);

// The receiver. Feed it the FM receiver's audio; it calls packet() with the 72 bytes of each frame it found (the
// caller checks the CRC) and the variant they came in
typedef void (*k5fsk_packet_fn)(const uint8_t *pkt, uint8_t variant, void *ctx);

typedef struct {
	uint32_t step;		// chip clock step per sample, Q32
	uint32_t ph;		// chip clock phase, Q32: transitions at 0.5, chip centers at 0
	int32_t lp;		// the 30 Hz low-pass that takes the baseline off, Q8
	int32_t a;		// its coefficient, Q16
	int32_t acc;		// the current chip's sum and sample count
	uint16_t cnt;
	bool last;		// the sign of the previous sample
	uint64_t hist;		// the last 64 hard chips, newest in bit 0
	uint32_t sync[8];	// the sync words' 32 chips per variant
	int8_t variant;		// -1 = hunting for a sync
	uint16_t ns;		// soft chips of the payload so far
	uint32_t frames;	// syncs found
	int16_t soft[K5FSK_PAYLOAD_CHIPS];
} k5fsk_rx_t;

void k5fsk_rx_init(k5fsk_rx_t *d, uint32_t rate_hz);
void k5fsk_rx_feed(k5fsk_rx_t *d, const int16_t *s, size_t n, k5fsk_packet_fn packet, void *ctx);
// A frame is coming in (after its sync)
bool k5fsk_rx_busy(const k5fsk_rx_t *d);

#endif
