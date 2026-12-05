// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// Two listeners on the FM receive audio that the APRS receive path taps (aprs_ax25_rx_service):
//
// - POCSAG 1200 (ITU-R M.584, the paging format DAPNET sends): a data slicer with clock recovery finds the sync
//   codeword (either polarity), then reads batches of 16 codewords. BCH(31,21) with one bit corrected, even parity.
//   Pages to one of two RICs are kept: alphanumeric (function 3) as text, numeric (function 0) as digits, a page
//   without message words as "TONE".
// - CTCSS: Goertzel filters on the 50 standard tones over 0.5 s of audio decimated to 1 kHz. The strongest tone wins
//   when it stands well above the others.
//
// Both only see what the receive audio carries: a radio whose audio path filters below 300 Hz hears no CTCSS, and a
// strong audio high-pass smears POCSAG's long runs of equal bits.
//
// Pure: no RTOS, no board. The radio task calls pager_rx_start and pager_rx_audio; the UI calls the rest. A page goes
// from the radio task to the UI through a small ring (one writer, one reader).
#ifndef RFOUNDRY_PAGER_H
#define RFOUNDRY_PAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAGER_TEXT_MAX	80u

typedef struct {
	uint32_t ric;
	uint8_t func;		// 0-3
	char text[PAGER_TEXT_MAX + 1];
} pager_msg_t;

// POCSAG on (with RICs; 0 = unused) or off
void pager_set(bool on, uint32_t ric1, uint32_t ric2);
// The CTCSS finder on or off
void pager_tone_find(bool on);
// Either listener wants the receive audio
bool pager_wanted(void);

// The radio task: the audio starts at this sample rate (Hz), then comes in blocks
void pager_rx_start(uint32_t rate_hz);
void pager_rx_audio(const int16_t *s, size_t n, uint32_t now_ms);

// The UI: the next page received, false when none
bool pager_take(pager_msg_t *out);
// The CTCSS tone heard, in 0.1 Hz (885 = 88.5 Hz); 0 = none
uint16_t pager_tone(void);
// Codewords seen in sync, and those corrected or dropped (for the about screen)
uint32_t pager_codewords(void);

// For the tests: a 32-bit codeword is valid (BCH and parity), and the codeword with one bit corrected (or 0 when it
// can't be)
bool pager_cw_ok(uint32_t cw);
uint32_t pager_cw_fix(uint32_t cw);
// The 32-bit codeword for 21 information bits (bit 31 flag, then 20 bits)
uint32_t pager_cw_make(uint32_t info21);

#endif
