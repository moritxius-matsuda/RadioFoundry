// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// The mallu front end (CONFIG_UI_MALLU): the screens of the mallu firmware on the UV-K5, laid out for a 160 px color
// panel, with the DMR functions added. It replaces RadioFoundry's own front end (ui_app.c and the screens it drives)
// and keeps everything behind it: the radio core, the codeplug, the settings store, messages and APRS. Only the
// entry points of ui_app.h, ui_notify and the splash are implemented here; ui.c runs them as before.
//
// Keys (UV-K5 name: DM-1701 key): MENU = green, EXIT = red, UP / DOWN = arrows and the channel knob, * = star,
// F = #, the digits. As on the K5: F then a digit, or the digit held, is what is printed on the K5's key (0 FM / DMR
// here, 1 band, 2 A / B, 3 VFO / MR, 4 frequency search, 5 Internet, 6 power, 7 VOX, 8 reverse (held: the repeater
// shift), 9 SMS); * scans, * held is the quad scan. # held opens the contacts, # twice locks and unlocks the keys.
// Side keys: SK2 = the 1750 Hz burst in FM, the timeslot in DMR; SK2 held = save the channel in FM, hear all in DMR;
// SK3 = TX power; P1 (left) = VFO / channel; P2 (right) = talk group entry.
//
// The main screen has two panes, A left and B right, as the K5's two VFOs: each a channel of any zone or a VFO, the
// selected one framed. The radio is on the selected one; with dual watch on it listens to both.
//
// The K5's extras: VFO A-D with quad scan (* long), a frequency search with CTCSS, a POCSAG pager, and channels
// named "GW <call>" or "PKT" that K5 SMS to that gateway and APRS messages visit on their own and leave again.
#include "config.h"

#if CONFIG_UI_MALLU

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "gfx.h"
#include "font.h"
#include "ui.h"
#include "ui_app.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "input/input.h"
#include "radio/radio.h"
#include "codeplug/codeplug.h"
#include "settings/settings.h"
#if CONFIG_APRS
#include "ui_svc_aprs.h"
#include "aprs/k5sms.h"
#endif
#if CONFIG_APRS_RX
#include "aprs/pager.h"
#endif
#if CONFIG_PACKET
#include "aprs/ax25link.h"
#include "aprs/packet.h"
#endif

#ifndef RFOUNDRY_RELEASE
#define RFOUNDRY_RELEASE ""
#endif

void ui_crit_enter(void);
void ui_crit_exit(void);

// --- look: the mallu LCD, dark ink on greenish glass ---

#define GLASS		RGB565(0xC8, 0xD8, 0xA8)
#define INK		RGB565(0x1F, 0x2A, 0x17)
#define TINY		(&font_5x8)
#define SMALL		(&font_6x12)
#define BIG		(&font_8x16)
#define HUGE		(&font_12x24)

#define ENTRY_MS	1200u	// multi-tap: the same key again within this cycles the letter
#define POPUP_MS	6000u
#define NOTE_MS		2500u

static int W, H;

#define ST_OFF(f)	offsetof(settings_t, f)

static void fill(int x, int y, int w, int h, bool ink) { gfx_fill(x, y, w, h, ink ? INK : GLASS); }

// Text, white on black when inverse (the K5's GFX_Invert of a text cell). Returns the x after it
static int text(const font_t *f, int x, int y, const char *s, bool inverse)
{
	if (inverse)
		return gfx_text_bg(f, x, y, s, GLASS, INK);
	return gfx_text(f, x, y, s, INK);
}

static int width(const font_t *f, const char *s) { return gfx_text_width(f, s); }

static void centered(const font_t *f, int x0, int w, int y, const char *s, bool inverse)
{
	char fit[40];
	gfx_text_fit(f, s, w, fit, sizeof fit);
	text(f, x0 + (w - width(f, fit)) / 2, y, fit, inverse);
}

static void right(const font_t *f, int y, const char *s, bool inverse)
{
	text(f, W - width(f, s) - 1, y, s, inverse);
}

static void frame(int x, int y, int w, int h) { gfx_rect(x, y, w, h, INK); }

// The K5 header: title centered in the small font, optional texts left and right, a double line under it
static void header(const char *title, const char *l, const char *r)
{
	centered(SMALL, 0, W, 0, title, false);
	if (l != NULL)
		text(TINY, 1, 2, l, false);
	if (r != NULL)
		right(TINY, 2, r, false);
	fill(0, 12, W, 2, true);
}

static void footer(const char *s)
{
	fill(0, H - 11, W, 1, true);
	centered(TINY, 0, W, H - 9, s, false);
}

// --- state ---

typedef enum { S_MAIN, S_LAUNCH, S_MENU, S_SMS, S_LIST, S_READ, S_WRITE, S_CONTACTS, S_ZONES, S_CHANNELS, S_FC,
	S_PAGER, S_PKT, S_NET } screen_t;
static const char *const SCREEN_NAMES[] = { "home", "launcher", "settings", "sms", "inbox", "message", "write",
	"contacts", "zones", "channels", "freq-search", "pager", "packet", "internet" };

static screen_t scr;
static const radio_view_t *V;
static radio_view_t view_none;
static uint32_t now;
static bool dirty, wake_req, power_off_due, locked;
static uint8_t brightness = 100;
static uint32_t draws;

// the K5's extras: their state that the main screen reads (the code is further down, with the settings)
static uint32_t qv[4];		// VFO A-D
static uint8_t qsel;		// the one in use
static bool quad;		// quad scan running
static int16_t visit_pos = -1;	// on a GW or PKT channel for a message: its zone position, else -1
static bool visit_pending;	// ... on the way there, the message not sent yet
static void draw_quad(void);

// popup (a message or call that came in) and the one-line note at the bottom of the main screen
static char pop_title[24], pop_text[48];
static uint32_t pop_until;
static char note[40];
static uint32_t note_until;

static void set_note(const char *s)
{
	snprintf(note, sizeof note, "%s", s);
	note_until = now + NOTE_MS;
	dirty = true;
}

static void popup(const char *title, const char *body)
{
	snprintf(pop_title, sizeof pop_title, "%s", title);
	snprintf(pop_text, sizeof pop_text, "%s", body != NULL ? body : "");
	pop_until = now + POPUP_MS;
	wake_req = true;
	dirty = true;
}

// --- formats ---

static void fmt_freq(char *out, size_t n, uint32_t hz)
{
	snprintf(out, n, "%3lu.%05lu", (unsigned long)(hz / 1000000u), (unsigned long)(hz % 1000000u / 10u));
}

static void fmt_tone(char *out, size_t n, const subtone_t *t)
{
	switch (t->type) {
	case TONE_CTCSS: snprintf(out, n, "%u.%u", (unsigned)(t->value / 10u), (unsigned)(t->value % 10u)); break;
	case TONE_DCS: snprintf(out, n, "D%03oN", (unsigned)t->value); break;
	case TONE_DCS_INV: snprintf(out, n, "D%03oI", (unsigned)t->value); break;
	default: snprintf(out, n, "OFF"); break;
	}
}

static bool is_dmr(void) { return V->ch.mode == RADIO_MODE_DMR; }

static const char *mode_name(uint8_t m)
{
	switch (m) {
	case RADIO_MODE_DMR: return "DMR";
	case RADIO_MODE_P25: return "P25";
	case RADIO_MODE_NXDN: return "NXDN";
	default: return "FM";
	}
}

static int s_unit(int16_t dbm) { return (dbm + 147) / 6; }	// S1 = -141 dBm ... S9 = -93 dBm

// --- multi-tap text input (the K5's textin.c, the same keys) ---

typedef enum { TI_UPPER, TI_LOWER, TI_DIGITS } ti_mode_t;
static const char *const TI_KEYS[10] = { " 0", ".,?!-/@1", "ABC2", "DEF3", "GHI4", "JKL5", "MNO6", "PQRS7", "TUV8",
	"WXYZ9" };

typedef struct {
	char *buf;
	uint8_t max;
	uint8_t mode;
	int8_t key;		// the key being cycled, -1 none
	uint8_t idx;
	uint32_t at;
} textin_t;

static void ti_start(textin_t *t, char *buf, uint8_t max, uint8_t mode)
{
	t->buf = buf;
	t->max = max;
	t->mode = mode;
	t->key = -1;
}

static bool ti_pending(const textin_t *t) { return t->key >= 0 && now - t->at < ENTRY_MS; }

static void ti_digit(textin_t *t, uint8_t d)
{
	size_t l = strlen(t->buf);
	if (t->mode == TI_DIGITS) {
		if (l < t->max) {
			t->buf[l] = (char)('0' + d);
			t->buf[l + 1] = 0;
		}
		return;
	}
	const char *set = TI_KEYS[d];
	if (ti_pending(t) && t->key == (int8_t)d && l > 0) {
		t->idx = (uint8_t)((t->idx + 1u) % strlen(set));
		l--;
	} else {
		if (l >= t->max)
			return;
		t->idx = 0;
	}
	char c = set[t->idx];
	if (t->mode == TI_LOWER && c >= 'A' && c <= 'Z')
		c = (char)(c - 'A' + 'a');
	t->buf[l] = c;
	t->buf[l + 1] = 0;
	t->key = (int8_t)d;
	t->at = now;
}

static void ti_back(textin_t *t)
{
	size_t l = strlen(t->buf);
	if (l > 0)
		t->buf[l - 1] = 0;
	t->key = -1;
}

static const char *ti_mode_name(const textin_t *t)
{
	return t->mode == TI_UPPER ? "ABC" : t->mode == TI_LOWER ? "abc" : "123";
}

static int digit_of(uint8_t act) { return act >= ACT_DIGIT_0 && act <= ACT_DIGIT_9 ? act - ACT_DIGIT_0 : -1; }

// --- main screen ---

typedef enum { E_NONE, E_CHANNEL, E_FREQ, E_TG } entry_t;
static uint8_t entry;
static char entry_buf[12];
static bool entry_private;
static bool fn;			// F was pressed: the next key is a function

static void draw_meter(void)
{
	const bool tx = V->state == RS_TX;
	const int16_t rssi = is_dmr() && V->dmr.state == RDMR_RX && V->dmr.rssi_dbm != 0 ? V->dmr.rssi_dbm : V->rssi_dbm;
	const int level = tx ? 0 : s_unit(rssi);
	const int y = 77;
	// 9 S units and two +20 dB steps twice as wide: 13 slots across the panel
	const int slot = (W - 2) / 13;
	char d[2] = "0";
	for (int i = 0; i < 9; i++) {
		const int x = 1 + i * slot;
		d[0] = (char)('1' + i);
		text(TINY, x + (slot - 6) / 2, y, d, false);
		if (level >= i + 1)
			fill(x, y + 9, slot - 2, 4, true);
		else
			fill(x, y + 12, slot - 2, 1, true);
	}
	static const char *const PLUS[] = { "+20", "+40" };
	for (int i = 0; i < 2; i++) {
		const int x = 1 + (9 + i * 2) * slot;
		text(TINY, x + (2 * slot - 17) / 2, y, PLUS[i], false);
		if (!tx && rssi >= -73 + i * 20)
			fill(x, y + 9, 2 * slot - 2, 4, true);
		else
			fill(x, y + 12, 2 * slot - 2, 1, true);
	}
}

static void draw_envelope(int x, int y)
{
	frame(x, y, 9, 7);
	for (int i = 0; i < 4; i++) {
		gfx_pixel(x + 1 + i, y + 1 + i, INK);
		gfx_pixel(x + 7 - i, y + 1 + i, INK);
	}
}

static uint16_t unread_count(void)
{
	uint16_t n = ui_svc_msg_unread();
#if CONFIG_APRS
	aprs_msg_t m;
	for (uint8_t i = 0; i < ui_svc_aprs_msg_count(); i++)
		if (ui_svc_aprs_msg(i, &m, false) && !m.read)
			n++;
#endif
	return n;
}

// --- the two panes (dual watch, docs/ux/dual-watch.md): A left, B right, as the K5's two VFOs, each a channel of
// any zone or one of the two VFOs. The radio is on the selected one. The other is kept as UI_SET_DUAL_B's code (a
// channel number, or UI_DUAL_B_VFO + which VFO), with UI_DUAL_ON while the watch is wanted and UI_DUAL_B_SEL when B
// is the selected pane ---

#define DW_PAUSE_MS	3000u	// a key on the main screen holds the watch off this long
#define PANE_READ_MS	2000u	// the other pane's channel is read again this often (its VFO may have changed)

static uint8_t psel;		// the selected pane: 0 A (left), 1 B (right)
static bool dw;			// dual watch wanted
static int32_t other_code;	// the other pane, 0 = none yet
static int32_t sel_code;	// the selected pane, as last seen on the radio
static channel_t other_ch, sel_ch;	// what a pane shows while the radio is not on it
static bool other_ok, sel_ok, sel_vfo;
static uint16_t other_pos, sel_pos;	// position in the zone on view + 1 (CHnnn), 0 = not in it
static char other_tg[24];	// the other pane's talk group (DMR)
static uint32_t other_at, dw_hold;
static zone_t pz;		// a zone read for the panes (the lists have their own)

static bool code_is_vfo(int32_t c) { return c >= (int32_t)UI_DUAL_B_VFO && c <= (int32_t)UI_DUAL_B_VFO2; }

static int32_t view_code(void)
{
	return V->vfo ? (int32_t)UI_DUAL_B_VFO + (V->vfo_index & 1) : (int32_t)V->channel_number;
}

// The watch has the radio on the other pane now
static bool on_other(void) { return V->scan == 3u && other_code != 0 && view_code() == other_code; }

static void pane_save(void)
{
	(void)ui_svc_setting_set(UI_SET_DUAL_B,
		(other_code & UI_DUAL_CODE) | (dw ? UI_DUAL_ON : 0) | (psel ? UI_DUAL_B_SEL : 0));
}

static void ref_here(ui_dual_ref_t *r)
{
	*r = (ui_dual_ref_t){ .vfo = V->vfo, .zone = V->zone_index,
			      .pos = V->vfo ? (uint16_t)(V->vfo_index & 1u) : V->zone_pos };
}

static bool ref_same(const ui_dual_ref_t *a, const ui_dual_ref_t *b)
{
	return a->vfo == b->vfo && a->pos == b->pos && (a->vfo || a->zone == b->zone);
}

// Where a code is: a VFO, or the channel, looked for in the zone on view first
static bool code_ref(int32_t code, ui_dual_ref_t *r)
{
	if (code_is_vfo(code)) {
		*r = (ui_dual_ref_t){ .vfo = true, .zone = 0, .pos = (uint16_t)(code - (int32_t)UI_DUAL_B_VFO) };
		return true;
	}
	const uint16_t n = codeplug_zone_count();
	for (uint16_t k = 0; code > 0 && k < n; k++) {
		const uint16_t zi = (uint16_t)((V->zone_index + k) % n);
		if (!codeplug_zone(zi, &pz))
			continue;
		for (uint16_t p = 0; p < pz.count; p++) {
			if (pz.channels[p] == (uint16_t)code) {
				*r = (ui_dual_ref_t){ .vfo = false, .zone = zi, .pos = p };
				return true;
			}
		}
	}
	return false;
}

static void other_load(void)
{
	other_ok = false;
	other_pos = 0;
	other_tg[0] = 0;
	if (code_is_vfo(other_code)) {
		other_ok = ui_svc_vfo_get((uint8_t)(other_code - (int32_t)UI_DUAL_B_VFO), &other_ch);
	} else if (other_code > 0 && codeplug_channel((uint16_t)other_code, &other_ch)) {
		other_ok = true;
		if (codeplug_zone(V->zone_index, &pz)) {
			for (uint16_t p = 0; p < pz.count; p++) {
				if (pz.channels[p] == (uint16_t)other_code) {
					other_pos = (uint16_t)(p + 1u);
					break;
				}
			}
		}
	}
	contact_t k;
	if (other_ok && other_ch.contact != 0 && codeplug_contact(other_ch.contact, &k))
		snprintf(other_tg, sizeof other_tg, "%s %lu", k.type == CONTACT_PRIVATE ? "PC" : "TG", (unsigned long)k.id);
}

// Every tick: the selected pane follows the radio while it is on it; the other is read again now and then
static void pane_tick(void)
{
	if (V == &view_none)
		return;
	if (!on_other()) {
		sel_code = view_code();
		sel_ch = V->ch;
		sel_ok = true;
		sel_vfo = V->vfo;
		sel_pos = V->vfo ? 0u : (uint16_t)(V->zone_pos + 1u);
		if ((int32_t)(now - other_at) >= 0) {
			other_load();
			other_at = now + PANE_READ_MS;
			dirty = true;
		}
	}
	// dual watch: on again once the keys have been left alone, back on the main screen with nothing else going
	if (!dw || V->scan != 0u || V->state == RS_TX || scr != S_MAIN || quad || entry != E_NONE || visit_pos >= 0 ||
	    (int32_t)(now - dw_hold) < 0)
		return;
	ui_dual_ref_t ref[2];
	ref_here(&ref[0]);
	dw_hold = now + DW_PAUSE_MS;	// a refusal is tried again after the pause
	if (code_ref(other_code, &ref[1]) && !ref_same(&ref[0], &ref[1]))
		(void)ui_svc_dual(ref, 0);
}

// A key on the main screen: the watch stops on the selected pane, which the keys act on (the K5's dual watch too)
static void dw_pause(void)
{
	if (V->scan == 3u)
		ui_svc_dual(NULL, 0);
	dw_hold = now + DW_PAUSE_MS;
}

// Put the radio on r, the other pane being keep. Through the dual watch, which reaches any zone and either VFO;
// stopped again at once unless it is wanted
static bool go_ref(const ui_dual_ref_t *r, const ui_dual_ref_t *keep)
{
	ui_dual_ref_t ref[2] = { *r, *keep };
	if (ref_same(r, keep)) {	// both the same: the other pane becomes the other VFO
		ref[1] = (ui_dual_ref_t){ .vfo = true, .zone = 0, .pos = (uint16_t)(r->vfo ? (r->pos ^ 1u) : 0u) };
	}
	if (!ui_svc_dual(ref, 0))
		return false;
	if (!dw)
		ui_svc_dual(NULL, 0);
	dw_hold = now + DW_PAUSE_MS;
	return true;
}

// F 2 (the K5's A / B): the other pane becomes the selected one. A first B is the other VFO
static void pane_switch(void)
{
	ui_dual_ref_t to, here;
	if (on_other() ? !code_ref(sel_code, &here) : false)
		return;
	if (!on_other())
		ref_here(&here);
	if (!code_ref(other_code, &to))
		to = (ui_dual_ref_t){ .vfo = true, .zone = 0, .pos = (uint16_t)(here.vfo ? (here.pos ^ 1u) : 1u) };
	if (ref_same(&to, &here) || !go_ref(&to, &here)) {
		set_note("NO OTHER VFO");
		return;
	}
	// the panes swap roles: what the radio leaves is the other pane now
	other_code = sel_code;
	other_ch = sel_ch;
	other_ok = sel_ok;
	other_pos = sel_pos;
	other_tg[0] = 0;
	other_at = now + 1000u;
	psel ^= 1u;
	pane_save();
	set_note(psel ? "VFO B" : "VFO A");
}

// F 3 (the K5's VFO / MR) on the selected pane: a channel goes to its VFO (A the first, B the second), the VFO back
// to the channel it came from
static void vfo_mr(void)
{
	if (V->vfo) {
		radio_req_vfo(false);
		return;
	}
	ui_dual_ref_t to = { .vfo = true, .zone = 0, .pos = psel }, keep;
	if (!code_ref(other_code, &keep))
		keep = (ui_dual_ref_t){ .vfo = true, .zone = 0, .pos = (uint16_t)(psel ^ 1u) };
	if (!go_ref(&to, &keep))
		radio_req_vfo(true);
}

static void dw_set(bool on)
{
	dw = on;
	if (dw && other_code == 0)	// no B yet: the second VFO
		other_code = (int32_t)UI_DUAL_B_VFO + (V->vfo ? ((V->vfo_index & 1) ^ 1) : 1);
	if (!dw && V->scan == 3u)
		ui_svc_dual(NULL, 0);
	dw_hold = now;
	pane_save();
}

static void pane_init(void)
{
	const int32_t v = ui_svc_setting_get(UI_SET_DUAL_B);
	other_code = v & UI_DUAL_CODE;
	if (other_code == UI_DUAL_CODE)
		other_code = 0;
	dw = (v & UI_DUAL_ON) != 0;
	psel = (v & UI_DUAL_B_SEL) ? 1u : 0u;
	other_ok = sel_ok = false;
	other_at = dw_hold = 0;
}

static void pane_text(int x0, int w, int y, const font_t *f, const char *s, bool inverse)
{
	char fit[32];
	gfx_text_fit(f, s, w - 8, fit, sizeof fit);
	text(f, x0 + 4, y, fit, inverse);
}

// One pane: its letter and place, the name or frequency big, the frequency or the shift, the mode, the tones or the
// talk group, the power. live: the radio is on it now, so the radio view's state (RX, TX, the caller) is its
static void draw_pane(uint8_t i, int x0, int w)
{
	const bool sel = i == psel;
	const bool live = sel != on_other();
	const channel_t *c = live ? &V->ch : sel ? (sel_ok ? &sel_ch : NULL) : (other_ok ? &other_ch : NULL);
	char t[40], f[16];
	if (sel) {
		frame(x0, 0, w, 72);
		frame(x0 + 1, 0, w - 2, 72);
	}
	snprintf(t, sizeof t, " %c ", 'A' + i);
	int x = text(TINY, x0 + 3, 2, t, sel) + 2;
	bool vfo;
	uint16_t pos;
	if (live) {
		vfo = V->vfo;
		pos = V->vfo ? 0u : (uint16_t)(V->zone_pos + 1u);
	} else if (sel) {
		vfo = sel_vfo;
		pos = sel_pos;
	} else {
		vfo = code_is_vfo(other_code);
		pos = other_pos;
	}
	if (vfo)
		snprintf(t, sizeof t, "VFO");
	else if (pos)
		snprintf(t, sizeof t, "CH%03u", (unsigned)pos);
	else if (!sel && other_code > 0)
		snprintf(t, sizeof t, "#%lu", (unsigned long)other_code);
	else
		t[0] = 0;
	text(TINY, x, 2, t, false);
	if (live && (V->state == RS_TX || V->state == RS_RX || (V->ch.mode == RADIO_MODE_DMR && V->dmr.state == RDMR_RX))) {
		const char *m = V->state == RS_TX ? "TX" : "RX";
		text(TINY, x0 + w - width(TINY, m) - 4, 2, m, true);
	}
	if (c == NULL) {
		centered(SMALL, x0, w, 26, other_code != 0 ? "---" : "F 2", false);
		if (other_code == 0)
			centered(TINY, x0, w, 42, "= VFO B", false);
		return;
	}
	const bool dmr = c->mode == RADIO_MODE_DMR;

	// big: what is typed, else the name, else the frequency
	fmt_freq(f, sizeof f, c->rx_hz);
	const char *big = c->name[0] != 0 && !vfo ? c->name : f;
	if (sel && entry != E_NONE) {
		static const char *const PRE[] = { "", "CH", "", "TG" };
		snprintf(t, sizeof t, "%s%s_", entry == E_TG && entry_private ? "PC" : PRE[entry], entry_buf);
		big = t;
	}
	if (width(BIG, big) <= w - 6)
		centered(BIG, x0, w, 12, big, false);
	else
		centered(SMALL, x0, w, 15, big, false);

	// the frequency under a name, else the shift
	char line[40];
	if (big != f) {
		snprintf(line, sizeof line, "%s", f);
	} else if (c->tx_hz != c->rx_hz && c->tx_hz != 0) {
		uint32_t d = c->tx_hz > c->rx_hz ? c->tx_hz - c->rx_hz : c->rx_hz - c->tx_hz;
		snprintf(line, sizeof line, "%c%lu.%03lu", c->tx_hz > c->rx_hz ? '+' : '-', (unsigned long)(d / 1000000u),
			 (unsigned long)(d % 1000000u / 1000u));
	} else {
		snprintf(line, sizeof line, "SIMPLEX");
	}
	centered(SMALL, x0, w, 30, line, false);

	// the mode, with the slot and color code or the shift
	if (dmr) {
		snprintf(line, sizeof line, "DMR TS%u CC%u", (unsigned)(live ? V->dmr.ts : c->timeslot),
			 (unsigned)(live ? V->dmr.cc : c->color_code));
	} else if (big != f && c->tx_hz != c->rx_hz && c->tx_hz != 0) {
		uint32_t d = c->tx_hz > c->rx_hz ? c->tx_hz - c->rx_hz : c->rx_hz - c->tx_hz;
		snprintf(line, sizeof line, "%s %c%lu.%03lu", mode_name(c->mode), c->tx_hz > c->rx_hz ? '+' : '-',
			 (unsigned long)(d / 1000000u), (unsigned long)(d % 1000000u / 1000u));
	} else {
		snprintf(line, sizeof line, "%s", mode_name(c->mode));
	}
	if (live && V->split == RADIO_SPLIT_REVERSE)
		snprintf(line + strlen(line), sizeof line - strlen(line), " R");
	pane_text(x0, w, 44, TINY, line, false);

	// DMR: the talk group, or who talks now; FM: the tones
	bool inv = false;
	if (dmr && live) {
		if (V->dmr.state == RDMR_RX || V->dmr.state == RDMR_RX_OTHER) {
			const char *nm = V->dmr.alias[0] ? V->dmr.alias : V->dmr.call.src_name;
			snprintf(line, sizeof line, "<%s", nm[0] ? nm : "");
			if (!nm[0])
				snprintf(line, sizeof line, "<%lu", (unsigned long)V->dmr.call.src);
			inv = true;
		} else {
			snprintf(line, sizeof line, "%s %lu", V->dmr.target_private ? "PC" : "TG", (unsigned long)V->dmr.target_id);
		}
	} else if (dmr) {
		snprintf(line, sizeof line, "%s", other_tg[0] && !sel ? other_tg : "");
	} else if (c->rx_tone.type != TONE_NONE || c->tx_tone.type != TONE_NONE) {
		char rt[10], tt[10];
		fmt_tone(rt, sizeof rt, &c->rx_tone);
		fmt_tone(tt, sizeof tt, &c->tx_tone);
		if (strcmp(rt, tt) == 0)
			snprintf(line, sizeof line, "CT %s", tt);
		else
			snprintf(line, sizeof line, "T%s R%s", tt, rt);
	} else {
		line[0] = 0;
	}
	pane_text(x0, w, 53, TINY, line, inv);

	// TX power and width, or the DMR talk group's name
	if (dmr && live && !inv && V->dmr.target_name[0])
		snprintf(line, sizeof line, "%s", V->dmr.target_name);
	else if (c->rx_only)
		snprintf(line, sizeof line, "RX ONLY");
	else
		snprintf(line, sizeof line, "%s %s",
			 board_power_name(live || c->power == CODEPLUG_POWER_DEFAULT ? V->power : c->power, c->tx_hz),
			 c->bw == RADIO_BW_25K ? "25K" : "12.5K");
	pane_text(x0, w, 62, TINY, line, false);
}

static void draw_main(void)
{
	char t[48], line[64];
	const bool tx = V->state == RS_TX;
	const int half = W / 2;

	if (quad) {
		right(TINY, 1, " QUAD ", true);
		draw_quad();
	} else {
		draw_pane(0, 0, half);
		draw_pane(1, half, W - half);
		if (psel == 0)	// the line between the panes, where no frame is
			fill(half, 0, 1, 72, true);
		else
			fill(half - 1, 0, 1, 72, true);
	}

	fill(0, 74, W, 2, true);
	draw_meter();

	// signal or TX time, battery on the right, symbols left of it
	const int16_t rssi = V->rssi_dbm;
	if (tx) {
		snprintf(line, sizeof line, "TX  %lu S", (unsigned long)(V->tx_elapsed_ms / 1000u));
	} else {
		int s = s_unit(rssi);
		if (s > 9)
			snprintf(line, sizeof line, "%d dBm S9+%d", rssi, rssi + 93);
		else if (s >= 1)
			snprintf(line, sizeof line, "%d dBm S%d", rssi, s);
		else
			snprintf(line, sizeof line, "%d dBm", rssi);
	}
	text(SMALL, 1, 92, line, false);
	if (settings_read_field(ST_OFF(mallu_flags), 1u) & SETTINGS_MALLU_BATT_PCT)
		snprintf(t, sizeof t, "%u%%", (unsigned)V->battery_pct);
	else
		snprintf(t, sizeof t, "%u.%02uV", (unsigned)(V->battery_mv / 1000u), (unsigned)(V->battery_mv % 1000u / 10u));
	right(SMALL, 92, t, false);
	int x = W - width(SMALL, t) - 5;
	if (locked) {
		x -= 7;
		frame(x, 96, 7, 5);
		frame(x + 1, 93, 5, 4);
		x -= 3;
	}
	uint16_t u = unread_count();
	if (u) {
		snprintf(t, sizeof t, "%u", (unsigned)u);
		x -= width(TINY, t);
		text(TINY, x, 94, t, false);
		x -= 11;
		draw_envelope(x, 94);
	}

	// bottom line: the note, F, the entry help, or squelch and the DMR state
	const char *bottom = NULL;
	if (note[0])
		bottom = note;
	else if (fn)
		bottom = "F - PRESS A KEY  (0-9 * #)";
	else if (entry == E_TG)
		bottom = "MENU = TALK  # = PC/TG  EXIT";
	else if (entry != E_NONE)
		bottom = "MENU = OK  EXIT = NO";
	else if (quad)
		bottom = "QUAD SCAN  ANY KEY = STOP";
	else if (visit_pos >= 0)
		bottom = visit_pending ? "GOING TO GW/PKT CHANNEL" : "ON GW/PKT CHANNEL";
	else if (V->scan && V->scan != 3u)
		bottom = "SCAN   * = STOP";
	if (bottom != NULL) {
		text(TINY, 1, 108, bottom, fn && !note[0]);
	} else {
		if (V->squelch)
			snprintf(line, sizeof line, "SQ %u", (unsigned)V->squelch);
		else
			snprintf(line, sizeof line, "SQ OPEN");
		size_t l = strlen(line);
		if (dw)
			l += (size_t)snprintf(line + l, sizeof line - l, "  DW");
		if (is_dmr()) {
			snprintf(line + l, sizeof line - l, "  ID %lu%s", (unsigned long)V->dmr.own_id, V->dmr.privacy ? "  ENC" : "");
		} else if (V->temporary) {
			snprintf(line + l, sizeof line - l, "  TEMP");
		}
		text(TINY, 1, 108, line, false);
	}
}

// --- popup over any screen ---

static int wrap(const char *s, int cols, const char **start, uint8_t *len, int max);

static void draw_popup(void)
{
	const int x = 6, y = 30, w = W - 12, h = 54;
	fill(x, y, w, h, false);
	frame(x, y, w, h);
	frame(x + 1, y + 1, w - 2, h - 2);
	fill(x + 2, y + 2, w - 4, 13, true);
	centered(SMALL, x, w, y + 3, pop_title, true);
	// two lines of the text, broken at spaces
	const char *st[2];
	uint8_t ln[2];
	const int n = wrap(pop_text, (w - 8) / 6, st, ln, 2);
	for (int i = 0; i < n; i++) {
		char l[28];
		const size_t k = ln[i] < sizeof l - 1 ? ln[i] : sizeof l - 1;
		memcpy(l, st[i], k);
		l[k] = 0;
		text(SMALL, x + 4, y + 19 + i * 13, l, false);
	}
	centered(TINY, x, w, y + h - 10, "EXIT = OK", false);
}

// --- launcher ---

typedef enum { APP_SMS, APP_SETTINGS, APP_CONTACTS, APP_ZONES, APP_CHANNELS, APP_FC, APP_PAGER, APP_NET, APP_PACKET,
	APPS } app_t;
static const char *const APP_NAMES[APPS] = { "SMS", "SETTINGS", "CONTACTS", "ZONES", "CHANNELS", "FREQ", "PAGER",
	"INTERNET", "PACKET" };
static uint8_t app_sel;

static void draw_icon(uint8_t app, int x, int y)
{
	switch (app) {
	case APP_SMS:
		frame(x, y + 3, 24, 16);
		for (int i = 0; i < 11; i++) {
			gfx_pixel(x + 1 + i, y + 4 + i * 2 / 3, INK);
			gfx_pixel(x + 22 - i, y + 4 + i * 2 / 3, INK);
		}
		break;
	case APP_SETTINGS:
		for (int i = 0; i < 3; i++) {
			fill(x, y + 3 + i * 7, 24, 1, true);
			fill(x + 4 + i * 7, y + 1 + i * 7, 4, 5, true);
		}
		break;
	case APP_CONTACTS:
		frame(x + 8, y, 9, 9);
		frame(x + 3, y + 11, 19, 10);
		break;
	case APP_ZONES:
		for (int i = 0; i < 3; i++)
			frame(x + i * 3, y + 9 - i * 4, 18, 12);
		break;
	case APP_FC:	// an antenna with waves
		fill(x + 11, y + 6, 2, 16, true);
		for (int i = 0; i < 3; i++) {
			fill(x + 6 - i * 3, y + 4 + i * 2, 1, 8 - i * 2 + i * 2, true);
			fill(x + 17 + i * 3, y + 4 + i * 2, 1, 8 - i * 2 + i * 2, true);
		}
		break;
	case APP_PAGER:	// a pager: a box with a little screen
		frame(x + 2, y + 2, 20, 19);
		frame(x + 5, y + 5, 14, 7);
		fill(x + 6, y + 15, 3, 3, true);
		fill(x + 15, y + 15, 3, 3, true);
		break;
	case APP_NET:	// a globe: a box with meridians and parallels
		frame(x + 2, y + 1, 21, 21);
		frame(x + 8, y + 1, 9, 21);
		fill(x + 2, y + 8, 21, 1, true);
		fill(x + 2, y + 15, 21, 1, true);
		break;
	case APP_PACKET:	// a terminal: a screen with a prompt and a cursor
		frame(x, y + 2, 24, 17);
		fill(x + 3, y + 6, 2, 2, true);
		fill(x + 5, y + 8, 2, 2, true);
		fill(x + 3, y + 10, 2, 2, true);
		fill(x + 9, y + 12, 6, 2, true);
		fill(x + 8, y + 19, 8, 3, true);
		break;
	default:
		for (int i = 0; i < 4; i++) {
			fill(x, y + 2 + i * 5, 3, 3, true);
			fill(x + 6, y + 3 + i * 5, 18, 1, true);
		}
		break;
	}
}

static void draw_launcher(void)
{
	char t[8];
	const int shown = 3;
	const int first = app_sel == 0 ? 0 : app_sel == APPS - 1 ? APPS - shown : app_sel - 1;
	header("MENU", first > 0 ? "<" : NULL, first + shown < APPS ? ">" : NULL);
	const int tw = (W - 8) / shown;
	for (int k = 0; k < shown; k++) {
		const int i = first + k;
		const int x = 2 + k * (tw + 2);
		const bool sel = i == app_sel;
		fill(x, 20, tw, 74, sel);
		gfx_rect(x, 20, tw, 74, INK);
		snprintf(t, sizeof t, "%d", i + 1);
		text(TINY, x + 3, 23, t, sel);
		if (i == APP_SMS) {
			uint16_t u = unread_count();
			if (u) {
				snprintf(t, sizeof t, "%u", (unsigned)u);
				text(TINY, x + tw - width(TINY, t) - 3, 23, t, !sel);
			}
		}
		if (sel) {
			// the icon in glass on ink: draw it into a glass box
			fill(x + 6, 34, tw - 12, 32, false);
		}
		draw_icon((uint8_t)i, x + (tw - 24) / 2, 38);
		centered(TINY, x, tw, 78, APP_NAMES[i], sel);
	}
	footer("UP/DOWN  MENU = OPEN  1-9");
}

// --- lists: messages, contacts, zones, channels ---

static uint16_t list_sel, list_count;

static void list_rows(uint16_t count, void (*row)(uint16_t i, char *out, size_t n, char *r, size_t rn))
{
	const int rows = (H - 16 - 12) / 11;
	const uint16_t first = list_sel >= rows ? (uint16_t)(list_sel - rows + 1) : 0;
	if (count == 0) {
		centered(BIG, 0, W, 50, "EMPTY", false);
		return;
	}
	for (int r = 0; r < rows && first + r < count; r++) {
		char l[40], rt[16];
		rt[0] = 0;
		uint16_t i = (uint16_t)(first + r);
		row(i, l, sizeof l, rt, sizeof rt);
		const int y = 16 + r * 11;
		const bool sel = i == list_sel;
		if (sel)
			fill(0, y - 1, W, 11, true);
		char fit[32];
		gfx_text_fit(SMALL, l, W - 4 - width(TINY, rt), fit, sizeof fit);
		text(SMALL, 2, y - 1, fit, sel);
		if (rt[0])
			text(TINY, W - width(TINY, rt) - 2, y + 1, rt, sel);
	}
}

// messages: 0 the DMR inbox, 1 the K5 / APRS inbox
static uint8_t folder;
static uint16_t reading;
static bool confirm;

static void msg_row(uint16_t i, char *out, size_t n, char *r, size_t rn)
{
	if (folder == 0) {
		ui_msg_t m;
		if (!ui_svc_msg_get(i, &m)) {
			out[0] = 0;
			return;
		}
		if (m.name[0])
			snprintf(out, n, "%c%s %s", m.unread ? '*' : m.sent ? '>' : ' ', m.name, m.text);
		else
			snprintf(out, n, "%c%lu %s", m.unread ? '*' : m.sent ? '>' : ' ', (unsigned long)m.src, m.text);
		snprintf(r, rn, "%lum", (unsigned long)(m.age_ms / 60000u));
		return;
	}
#if CONFIG_APRS
	aprs_msg_t m;
	if (ui_svc_aprs_msg((uint8_t)i, &m, false)) {
		snprintf(out, n, "%c%s %s", m.read ? ' ' : '*', m.from, m.text);
		return;
	}
#endif
	out[0] = 0;
	(void)r;
	(void)rn;
}

static uint16_t folder_count(uint8_t f)
{
#if CONFIG_APRS
	if (f == 1)
		return ui_svc_aprs_msg_count();
#endif
	return f == 0 ? ui_svc_msg_count() : 0;
}

static uint8_t sms_sel;

static void draw_sms(void)
{
	static const char *const ITEMS[] = { "Write SMS", "DMR inbox", "K5 / APRS inbox" };
	char r[12];
	header("SMS", NULL, NULL);
	for (int i = 0; i < 3; i++) {
		const int y = 18 + i * 14;
		const bool sel = i == sms_sel;
		if (sel)
			fill(0, y - 2, W, 14, true);
		text(SMALL, 4, y, ITEMS[i], sel);
		r[0] = 0;
		if (i == 1) {
			uint16_t u = ui_svc_msg_unread();
			if (u)
				snprintf(r, sizeof r, "%u NEW", (unsigned)u);
			else
				snprintf(r, sizeof r, "%u", (unsigned)ui_svc_msg_count());
		} else if (i == 2) {
			snprintf(r, sizeof r, "%u", (unsigned)folder_count(1));
		}
		text(TINY, W - width(TINY, r) - 3, y + 2, r, sel);
	}
	char id[32];
	snprintf(id, sizeof id, "MY ID: %lu", (unsigned long)V->dmr.own_id);
	footer(id);
}

static void draw_list(void)
{
	char r[12];
	list_count = folder_count(folder);
	if (list_count && list_sel >= list_count)
		list_sel = (uint16_t)(list_count - 1u);
	snprintf(r, sizeof r, "%u/%u", list_count ? (unsigned)list_sel + 1u : 0u, (unsigned)list_count);
	header(folder == 0 ? "DMR INBOX" : "K5 / APRS", NULL, r);
	list_rows(list_count, msg_row);
	footer("* = NEW   MENU = OPEN");
}

// word wrap into lines of at most `cols` characters
static int wrap(const char *s, int cols, const char **start, uint8_t *len, int max)
{
	int n = 0;
	while (*s && n < max) {
		while (*s == ' ')
			s++;
		int l = (int)strlen(s);
		if (l > cols) {
			l = cols;
			while (l > 0 && s[l] != ' ')
				l--;
			if (l == 0)
				l = cols;
		}
		start[n] = s;
		len[n++] = (uint8_t)l;
		s += l;
	}
	return n;
}

static char read_from[24], read_text[UI_MSG_TEXT_MAX + 1];
static bool read_sent;

static bool load_message(void)
{
	if (folder == 0) {
		ui_msg_t m;
		if (!ui_svc_msg_get(reading, &m))
			return false;
		if (m.name[0])
			snprintf(read_from, sizeof read_from, "%s", m.name);
		else
			snprintf(read_from, sizeof read_from, "%lu", (unsigned long)m.src);
		snprintf(read_text, sizeof read_text, "%s", m.text);
		read_sent = m.sent;
		ui_svc_msg_read(reading);
		return true;
	}
#if CONFIG_APRS
	aprs_msg_t m;
	if (ui_svc_aprs_msg((uint8_t)reading, &m, true)) {
		snprintf(read_from, sizeof read_from, "%s", m.from);
		snprintf(read_text, sizeof read_text, "%s", m.text);
		read_sent = false;
		return true;
	}
#endif
	return false;
}

static void draw_read(void)
{
	char r[12], line[28];
	snprintf(r, sizeof r, "%u/%u", (unsigned)reading + 1u, (unsigned)folder_count(folder));
	header(read_from, read_sent ? "TO" : "FROM", r);
	const char *start[7];
	uint8_t len[7];
	const int cols = (W - 2) / 6;
	const int n = wrap(read_text, cols < 26 ? cols : 26, start, len, 7);
	for (int i = 0; i < n; i++) {
		memcpy(line, start[i], len[i]);
		line[len[i]] = 0;
		text(SMALL, 1, 17 + i * 12, line, false);
	}
	footer(confirm ? "PRESS * AGAIN = DELETE" : "MENU = REPLY   * = DELETE");
}

// writing: TO, then the text
static char w_to[16], w_text[68];
static uint8_t w_field;
static textin_t ti_to, ti_text;
#if CONFIG_APRS
static bool via_aprs;		// a callsign gets an APRS message instead of a K5 SMS (Settings > SMS > Call via)
#endif

static void write_start(const char *to)
{
	snprintf(w_to, sizeof w_to, "%s", to != NULL ? to : "");
	w_text[0] = 0;
	ti_start(&ti_to, w_to, sizeof w_to - 1, TI_DIGITS);
	ti_start(&ti_text, w_text, sizeof w_text - 1, TI_UPPER);
	w_field = w_to[0] ? 1 : 0;
	scr = S_WRITE;
}

static bool all_digits(const char *s)
{
	if (!*s)
		return false;
	for (; *s; s++)
		if (*s < '0' || *s > '9')
			return false;
	return true;
}

static bool visit_send(const char *to, const char *text, bool via);

static void write_send(void)
{
	bool ok = false;
	if (w_text[0] == 0 || w_to[0] == 0) {
		set_note("NOTHING TO SEND");
		return;
	}
	if (all_digits(w_to)) {
		ok = ui_svc_msg_send((uint32_t)strtoul(w_to, NULL, 10), false, w_text);
	} else if ((w_to[0] == 'T' || w_to[0] == 't') && (w_to[1] == 'G' || w_to[1] == 'g') && all_digits(w_to + 2)) {
		ok = ui_svc_msg_send((uint32_t)strtoul(w_to + 2, NULL, 10), true, w_text);
	} else {
#if CONFIG_APRS
		if (visit_send(w_to, w_text, via_aprs)) {
			scr = S_MAIN;
			return;	// sent once the GW or PKT channel is tuned
		}
		ok = ui_svc_aprs_send_message(w_to, w_text, via_aprs ? 0 : APRS_MSG_K5);
#endif
	}
	set_note(ok ? "SENDING..." : "NOT SENT");
	scr = S_MAIN;
}

static void draw_write(void)
{
	char l[12];
	const bool blink = (now / 400u) & 1u;
	textin_t *ti = w_field == 0 ? &ti_to : &ti_text;
	snprintf(l, sizeof l, "%u/%u", (unsigned)strlen(w_text), (unsigned)(sizeof w_text - 1));
	header("NEW SMS", l, ti_mode_name(ti));

	text(TINY, 1, 18, "TO", w_field == 0);
	int x = text(SMALL, 16, 16, w_to, false);
	if (w_field == 0 && blink)
		fill(x, 27, 6, 1, true);
	const char *kind = !w_to[0] ? "ID, TG123 OR CALL" : all_digits(w_to) ? "DMR PRIVATE" :
		(w_to[0] == 'T' && w_to[1] == 'G') ? "DMR GROUP" :
#if CONFIG_APRS
		via_aprs ? "APRS" :
#endif
		"K5 SMS";
	right(TINY, 18, kind, false);
	fill(0, 29, W, 1, true);

	const int cols = (W - 2) / 6;
	char line[30];
	const int len = (int)strlen(w_text);
	for (int r = 0; r < 6; r++) {
		if (r * cols > len)
			break;
		snprintf(line, (size_t)cols + 1u, "%s", w_text + r * cols);
		text(SMALL, 1, 32 + r * 12, line, false);
	}
	if (w_field == 1) {
		const bool pend = ti_pending(&ti_text);
		const int pos = pend ? len - 1 : len;
		const int cx = 1 + (pos % cols) * 6, cy = 32 + (pos / cols) * 12;
		if (pend) {
			char c[2] = { w_text[pos], 0 };
			text(SMALL, cx, cy, c, true);
		} else if (blink) {
			fill(cx, cy + 11, 6, 1, true);
		}
	}
	footer(w_field == 0 ? "0-9 TYPE  # MODE  MENU = NEXT" : "* DEL  # MODE  MENU = SEND");
}

// contacts: the talk targets of the codeplug
static void contact_row(uint16_t i, char *out, size_t n, char *r, size_t rn)
{
	contact_t c;
	if (!codeplug_contact((uint16_t)(i + 1u), &c)) {
		out[0] = 0;
		return;
	}
	snprintf(out, n, "%s", c.name);
	snprintf(r, rn, "%s%lu", c.type == CONTACT_PRIVATE ? "PC " : c.type == CONTACT_ALL_CALL ? "ALL " : "",
		 (unsigned long)c.id);
}

static zone_t zone;	// the zone the channel list shows

static void zone_row(uint16_t i, char *out, size_t n, char *r, size_t rn)
{
	static zone_t z;	// static: a zone is too large for the UI task's stack
	if (!codeplug_zone(i, &z)) {
		out[0] = 0;
		return;
	}
	snprintf(out, n, "%s", z.name);
	if (i == V->zone_index)
		snprintf(r, rn, "NOW");
	else
		snprintf(r, rn, "%u CH", (unsigned)z.count);
}

static void channel_row(uint16_t i, char *out, size_t n, char *r, size_t rn)
{
	char name[CODEPLUG_NAME_LEN + 1];
	if (i >= zone.count || !codeplug_channel_name(zone.channels[i], name))
		name[0] = 0;
	snprintf(out, n, "%03u %s", (unsigned)i + 1u, name);
	if (i == V->zone_pos)
		snprintf(r, rn, "NOW");
}

static void draw_codeplug_list(const char *title, void (*row)(uint16_t, char *, size_t, char *, size_t))
{
	char r[12];
	snprintf(r, sizeof r, "%u/%u", list_count ? (unsigned)list_sel + 1u : 0u, (unsigned)list_count);
	header(title, NULL, r);
	list_rows(list_count, row);
	footer(scr == S_CONTACTS ? "MENU = TALK  EXIT" : "MENU = SELECT  EXIT");
}

static uint16_t count_contacts(void)
{
	contact_t c;
	uint16_t n = 0;
	while (n < 4096u && codeplug_contact((uint16_t)(n + 1u), &c))
		n++;
	return n;
}

// --- the talk target and the mode, through the UI services ---

// The VFO's mode: a channel keeps the codeplug's (copy it to the VFO first)
static void set_mode(uint8_t mode)
{
	if (!V->vfo)
		set_note("MODE: IN VFO ONLY (P1)");
	else
		ui_svc_mode(mode);
}

// Talk to the last caller: the talk group of a group call, the caller of a private one
static void call_back(void)
{
	const radio_dmr_call_t *k = &V->dmr.last;
	if (V->dmr.last_ms == 0 || k->src == 0) {
		set_note("NO CALL YET");
		return;
	}
	ui_svc_talk_to(k->group ? k->dst : k->src, !k->group, UI_TALK_TEMPORARY);
}

static void talk_to_contact(uint16_t index)
{
	contact_t c;
	if (codeplug_contact(index, &c))
		ui_svc_talk_to(c.id, c.type == CONTACT_PRIVATE, UI_TALK_TEMPORARY);
}

// --- the K5's extras: VFO A-D and quad scan, the frequency search, the pager, GW and PKT channels ---

static void st_put(size_t off, const void *v, size_t n)
{
	settings_t *st = settings_begin();
	memcpy((uint8_t *)st + off, v, n);
	settings_end(now);
}

static bool heard(void) { return V->state == RS_RX || (is_dmr() && V->dmr.state == RDMR_RX); }

// VFO A-D: four frequencies of the one VFO, as the K5 has them (2 m twice, 70 cm twice to start with)
static const uint32_t QV_DEFAULT[4] = { 145500000u, 144800000u, 433500000u, 438025000u };
static uint32_t qsync_until;	// a VFO change is on its way: the view still shows the frequency before
static uint8_t qpos;
static int8_t qheard = -1;
static uint32_t qnext;

static void qv_load(void)
{
	for (uint8_t i = 0; i < 4; i++) {
		uint32_t hz = settings_read_field(ST_OFF(mallu_vfo_hz) + 4u * i, 4u);
		qv[i] = hz != 0 ? hz : QV_DEFAULT[i];
	}
	qsel = (uint8_t)(settings_read_field(ST_OFF(mallu_vfo_sel), 1u) & 3u);
}

static void vfo_tune(uint32_t hz)
{
	if (!V->vfo)
		radio_req_vfo(true);
	radio_req_vfo_set(hz);
	qsync_until = now + 800u;
}

static void vfo_pick(uint8_t i)
{
	qsel = (uint8_t)(i & 3u);
	st_put(ST_OFF(mallu_vfo_sel), &qsel, 1);
	vfo_tune(qv[qsel]);
}

// the VFO tuned by hand (arrows, knob, a typed frequency): the VFO in use keeps the new frequency
static void vfo_follow(void)
{
	if (!V->vfo || quad || scr == S_FC || (int32_t)(now - qsync_until) < 0 || V->ch.rx_hz == 0 ||
	    V->ch.rx_hz == qv[qsel])
		return;
	qv[qsel] = V->ch.rx_hz;
	st_put(ST_OFF(mallu_vfo_hz) + 4u * qsel, &qv[qsel], 4);
}

// quad scan: A, B, C, D in turn, a quarter second each; a signal holds it until 3 s after it ends
static void quad_start(void)
{
	if (V->scan)
		ui_svc_scan(false);
	quad = true;
	qpos = qsel;
	qheard = -1;
	vfo_tune(qv[qpos]);
	qnext = now + 400u;
	set_note("QUAD SCAN");
}

static void quad_stop(void)
{
	quad = false;
	vfo_pick(qheard >= 0 ? (uint8_t)qheard : qpos);
	char t[16];
	snprintf(t, sizeof t, "VFO %c", 'A' + qsel);
	set_note(t);
}

static void quad_tick(void)
{
	if (!quad)
		return;
	if (heard() && V->ch.rx_hz == qv[qpos]) {
		if (qheard != (int8_t)qpos) {
			qheard = (int8_t)qpos;
			dirty = true;
		}
		qnext = now + 3000u;
		return;
	}
	if ((int32_t)(now - qnext) < 0)
		return;
	qpos = (uint8_t)((qpos + 1u) & 3u);
	radio_req_vfo_set(qv[qpos]);
	qnext = now + 250u;
	dirty = true;
}

static void draw_quad(void)
{
	for (uint8_t i = 0; i < 4; i++) {
		const int y = 11 + i * 16;
		char t[24], f[16];
		fmt_freq(f, sizeof f, qv[i]);
		snprintf(t, sizeof t, "%c %s", 'A' + i, f);
		const bool hit = qheard == (int8_t)i;	// heard last: in ink
		if (hit)
			fill(12, y - 1, W - 13, 16, true);
		text(BIG, 14, y, t, hit);
		if (i == qpos)
			text(BIG, 2, y, ">", false);
	}
}

// --- frequency search (the K5's FC): sweep the band for a strong signal near by, then name its CTCSS tone ---

#define FC_STEP		12500u
#define FC_LOCK_DBM	(-80)	// a transmitter next to us, not a repeater far away
#define FC_SETTLE_MS	60u

static const uint32_t FC_LO[2] = { 144000000u, 430000000u }, FC_HI[2] = { 146000000u, 440000000u };
static struct {
	uint8_t band;		// 0 2 m, 1 70 cm
	bool found, was_vfo;
	uint32_t hz, saved_hz, tuned_at, asked_at, best_hz;
	int16_t best_dbm;
} fc;

static void fc_ask(uint32_t hz)
{
	fc.hz = hz;
	fc.tuned_at = 0;
	fc.asked_at = now;
	radio_req_vfo_set(hz);
	dirty = true;
}

static void fc_search(void)
{
	fc.found = false;
	fc.best_dbm = -200;
	fc.best_hz = 0;
	if (!V->vfo)
		radio_req_vfo(true);
	fc_ask(FC_LO[fc.band]);
}

static void fc_open(void)
{
	quad = false;
	if (V->scan)
		ui_svc_scan(false);
	fc.was_vfo = V->vfo;
	fc.saved_hz = V->vfo ? V->ch.rx_hz : qv[qsel];
	fc.band = V->ch.rx_hz >= 400000000u ? 1 : 0;
	scr = S_FC;
#if CONFIG_APRS_RX
	pager_tone_find(true);
#endif
	fc_search();
}

static void fc_close(bool keep)
{
	uint16_t tone = 0;
#if CONFIG_APRS_RX
	tone = pager_tone();
	pager_tone_find(false);
#endif
	if (keep) {
		qv[qsel] = fc.hz;
		st_put(ST_OFF(mallu_vfo_hz) + 4u * qsel, &qv[qsel], 4);
		vfo_tune(fc.hz);
		if (tone != 0) {
			subtone_t t = { .type = TONE_CTCSS, .value = tone };
			radio_req_tone(RADIO_TONE_BOTH, t);
		}
		set_note(tone ? "TAKEN WITH CTCSS" : "TAKEN");
	} else if (fc.was_vfo) {
		vfo_tune(fc.saved_hz);
	} else {
		radio_req_vfo_set(fc.saved_hz);
		radio_req_vfo(false);
		qsync_until = now + 800u;
	}
	scr = S_MAIN;
}

static void fc_tick(void)
{
	if (scr != S_FC || fc.found)
		return;
	if (V->ch.rx_hz == fc.hz && fc.tuned_at == 0)
		fc.tuned_at = now;
	const bool settled = fc.tuned_at != 0 && now - fc.tuned_at >= FC_SETTLE_MS;
	if (!settled && now - fc.asked_at < 500u)
		return;
	if (settled) {
		const int16_t d = V->rssi_dbm;
		if (d > fc.best_dbm) {
			fc.best_dbm = d;
			fc.best_hz = fc.hz;
		}
		if (d >= FC_LOCK_DBM) {
			fc.found = true;
			dirty = true;
			ui_svc_beep(UI_BEEP_MESSAGE);
			return;
		}
	}
	uint32_t next = fc.hz + FC_STEP;
	fc_ask(next > FC_HI[fc.band] ? FC_LO[fc.band] : next);
}

static void draw_fc(void)
{
	char t[32], f[16];
	header("FREQ SEARCH", NULL, fc.band ? "70CM" : "2M");
	fmt_freq(f, sizeof f, fc.hz);
	centered(width(HUGE, f) <= W - 4 ? HUGE : BIG, 0, W, 20, f, false);
	if (!fc.found) {
		centered(SMALL, 0, W, 50, "SEARCHING...", false);
		if (fc.best_hz != 0) {
			fmt_freq(f, sizeof f, fc.best_hz);
			snprintf(t, sizeof t, "BEST %s %d", f, fc.best_dbm);
			centered(TINY, 0, W, 68, t, false);
		}
		footer("1 = 2M  2 = 70CM  EXIT");
		return;
	}
	snprintf(t, sizeof t, "%d dBm", V->rssi_dbm);
	centered(SMALL, 0, W, 50, t, false);
	uint16_t tone = 0;
#if CONFIG_APRS_RX
	tone = pager_tone();
#endif
	if (tone)
		snprintf(t, sizeof t, " CTCSS %u.%u ", (unsigned)(tone / 10u), (unsigned)(tone % 10u));
	else
		snprintf(t, sizeof t, "CTCSS: LISTENING");
	centered(SMALL, 0, W, 66, t, tone != 0);
	footer("MENU = TAKE  * = AGAIN  EXIT");
}

static void key_fc(const input_event_t *ev)
{
	switch (ev->action) {
	case ACT_SELECT:
		if (fc.found)
			fc_close(true);
		break;
	case ACT_BACK: fc_close(false); break;
	case ACT_QUICK: fc_search(); break;
	case ACT_DIGIT_1: fc.band = 0; fc_search(); break;
	case ACT_DIGIT_2: fc.band = 1; fc_search(); break;
	default: break;
	}
}

// --- pager: POCSAG pages to our two RICs (core/aprs/pager.h), the last six kept until power off ---

#define PAGER_RIC_MAX	2097151u	// 21 bits
#define PAGES		6u
static uint8_t page_n, page_sel;
#if CONFIG_APRS_RX
static struct {
	uint32_t ric;
	char text[PAGER_TEXT_MAX + 1];
} pages[PAGES];

static bool pager_on(void) { return (settings_read_field(ST_OFF(mallu_flags), 1u) & SETTINGS_MALLU_PAGER) != 0; }
static uint32_t ric_get(bool second) { return settings_read_field(ST_OFF(pager_ric) + (second ? 4u : 0u), 4u); }
static void pager_apply(void) { pager_set(pager_on(), ric_get(false), ric_get(true)); }

static void pager_onoff(bool on)
{
	uint8_t f = (uint8_t)settings_read_field(ST_OFF(mallu_flags), 1u);
	f = (uint8_t)(on ? (f | SETTINGS_MALLU_PAGER) : (f & ~SETTINGS_MALLU_PAGER));
	st_put(ST_OFF(mallu_flags), &f, 1);
	pager_apply();
}

static void ric_set(bool second, uint32_t r)
{
	if (r > PAGER_RIC_MAX)
		r = 0;
	st_put(ST_OFF(pager_ric) + (second ? 4u : 0u), &r, 4);
	pager_apply();
}
#endif

static void pager_poll(void)
{
#if CONFIG_APRS_RX
	pager_msg_t m;
	while (pager_take(&m)) {
		memmove(&pages[1], &pages[0], sizeof pages[0] * (PAGES - 1u));
		pages[0].ric = m.ric;
		memcpy(pages[0].text, m.text, sizeof pages[0].text);
		if (page_n < PAGES)
			page_n++;
		page_sel = 0;
		char t[24];
		snprintf(t, sizeof t, "PAGE %lu", (unsigned long)m.ric);
		popup(t, m.text);
		ui_svc_beep(UI_BEEP_MESSAGE);
	}
#endif
}

static void draw_pager(void)
{
	char r[12];
	snprintf(r, sizeof r, "%u/%u", page_n ? (unsigned)page_sel + 1u : 0u, (unsigned)page_n);
	header("PAGER", NULL, r);
#if CONFIG_APRS_RX
	if (page_n == 0) {
		centered(BIG, 0, W, 40, pager_on() ? "NO PAGES" : "PAGER OFF", false);
		footer(pager_on() ? "EXIT" : "SETTINGS > PAGER");
		return;
	}
	char line[40];
	snprintf(line, sizeof line, "RIC %lu", (unsigned long)pages[page_sel].ric);
	text(TINY, 1, 16, line, false);
	const char *start[6];
	uint8_t len[6];
	const int cols = (W - 2) / 6;
	const int n = wrap(pages[page_sel].text, cols < 26 ? cols : 26, start, len, 6);
	for (int i = 0; i < n; i++) {
		char l[28];
		memcpy(l, start[i], len[i]);
		l[len[i]] = 0;
		text(SMALL, 1, 27 + i * 12, l, false);
	}
	footer("UP/DOWN  EXIT");
#else
	centered(BIG, 0, W, 40, "NO PAGER", false);
	footer("EXIT");
#endif
}

static void key_pager(const input_event_t *ev)
{
	if (ev->action == ACT_BACK)
		scr = S_MAIN;
	else if (page_n && ev->action == ACT_NAV_UP)
		page_sel = (uint8_t)((page_sel + page_n - 1u) % page_n);
	else if (page_n && ev->action == ACT_NAV_DOWN)
		page_sel = (uint8_t)((page_sel + 1u) % page_n);
}

// --- GW and PKT channels: a K5 SMS to a gateway goes out on the zone's channel named "GW <its call>", an APRS
// message on the one named "PKT". The radio stays there for the answer and then goes back: 30 s after the gateway's
// last answer (2 min without one), 60 s after a PKT message ---

static uint16_t visit_back;
static bool visit_back_vfo, visit_aprs, visit_gw;
static uint32_t visit_until, visit_asked;
static char visit_to[16], visit_text[68];

static bool same_ci(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		char x = a[i], y = b[i];
		if (x >= 'a' && x <= 'z')
			x = (char)(x - 32);
		if (y >= 'a' && y <= 'z')
			y = (char)(y - 32);
		if (x != y)
			return false;
		if (x == 0)
			return true;
	}
	return true;
}

// the channel in this zone named "<kind>" or "<kind> <call>" (call NULL: any), its position or -1. found (if not NULL)
// gets what follows the kind
static int find_kind(const char *kind, const char *call, char *found)
{
	static zone_t z;	// static: a zone is too large for the UI task's stack
	if (!codeplug_zone(V->zone_index, &z))
		return -1;
	const size_t k = strlen(kind);
	char name[CODEPLUG_NAME_LEN + 1];
	for (uint16_t i = 0; i < z.count; i++) {
		if (!codeplug_channel_name(z.channels[i], name) || !same_ci(name, kind, k) ||
		    (name[k] != ' ' && name[k] != 0))
			continue;
		const char *rest = name + k;
		while (*rest == ' ')
			rest++;
		if (call == NULL || same_ci(rest, call, strlen(call) + 1u)) {
			if (found != NULL)
				strcpy(found, rest);
			return (int)i;
		}
	}
	return -1;
}

static bool visit_send(const char *to, const char *msg, bool via)
{
	const int pos = via ? find_kind("PKT", NULL, NULL) : find_kind("GW", to, NULL);
	if (pos < 0 || (!V->vfo && V->zone_pos == (uint16_t)pos && visit_pos < 0))
		return false;	// no such channel, or on it already: sent as usual
	if (visit_pos < 0) {
		visit_back = V->zone_pos;
		visit_back_vfo = V->vfo;
	}
	visit_pos = (int16_t)pos;
	visit_gw = !via;
	visit_aprs = via;
	snprintf(visit_to, sizeof visit_to, "%s", to);
	snprintf(visit_text, sizeof visit_text, "%s", msg);
	visit_pending = true;
	visit_asked = now;
	if (quad)
		quad = false;
	if (V->vfo)
		radio_req_vfo(false);
	radio_req_zone_pos((uint16_t)pos);
	set_note(via ? "TO THE PKT CHANNEL" : "TO THE GW CHANNEL");
	return true;
}

// an APRS or K5 message came in: the gateway answered, stay 30 s more
static void visit_answer(const char *from)
{
	if (visit_pos >= 0 && !visit_pending && visit_gw && same_ci(from, visit_to, strlen(visit_to)))
		visit_until = now + 30000u;
}

static void visit_tick(void)
{
	if (visit_pos < 0)
		return;
	const bool there = !V->vfo && V->zone_pos == (uint16_t)visit_pos;
	if (visit_pending) {
		if (there) {
			bool ok = false;
#if CONFIG_APRS
			ok = ui_svc_aprs_send_message(visit_to, visit_text, visit_aprs ? 0 : APRS_MSG_K5);
#endif
			set_note(ok ? "SENDING..." : "NOT SENT");
			visit_pending = false;
			visit_until = now + (visit_gw ? 120000u : 60000u);
		} else if (now - visit_asked > 3000u) {
			visit_pending = false;
			visit_pos = -1;
			set_note("CHANNEL NOT REACHED");
		}
		dirty = true;
		return;
	}
	if (!there) {	// the user went somewhere else: no way back now
		visit_pos = -1;
		return;
	}
	if ((int32_t)(now - visit_until) < 0 || heard() || V->state == RS_TX)
		return;
	visit_pos = -1;
	if (visit_back_vfo)
		radio_req_vfo(true);
	else
		radio_req_zone_pos(visit_back);
	set_note("BACK");
}

// --- packet radio: a terminal for a connection of our own (aprs/packet.h). Packet uses the zone's "PKT" channel: the
// radio goes there while the terminal is open, a connection runs or the host's KISS program sends connected-mode
// frames, and comes back 60 s after the last activity. Without a PKT channel packet uses the channel in use ---

#if CONFIG_PACKET
#define PK_LINES	40
#define PK_COLS		31	// TINY on 160 px
static char pk_log[PK_LINES][PK_COLS + 1];
static uint8_t pk_head, pk_n = 1;	// a ring of lines, the last one being filled
static uint8_t pk_scroll;		// lines back from the newest
static char pk_call[12], pk_via[24], pk_line[64], pk_peer[12];
static textin_t ti_pk_call, ti_pk_via, ti_pk_line;
static uint8_t pk_field;		// the connect form: 0 call, 1 via
static bool pk_ask_disc, pk_gave_up;
static uint16_t pk_events_seen;
static uint8_t pk_state;
static int16_t pk_pos = -1;		// the PKT channel the radio was taken to, else -1
static uint16_t pk_back;
static bool pk_back_vfo;
static uint32_t pk_asked;

static char *pk_cur(void) { return pk_log[(pk_head + pk_n - 1u) % PK_LINES]; }

static void pk_newline(void)
{
	if (pk_n < PK_LINES)
		pk_n++;
	else
		pk_head = (uint8_t)((pk_head + 1u) % PK_LINES);
	pk_cur()[0] = 0;
}

static void pk_put(char c)
{
	if (c == '\n') {
		pk_newline();
		return;
	}
	if ((unsigned char)c < 32u)
		return;
	if ((unsigned char)c >= 127u)
		c = '?';
	char *l = pk_cur();
	size_t n = strlen(l);
	if (n >= PK_COLS) {
		pk_newline();
		l = pk_cur();
		n = 0;
	}
	l[n] = c;
	l[n + 1] = 0;
}

static void pk_say(const char *s)
{
	if (pk_cur()[0])
		pk_newline();
	for (const char *p = "*** "; *p; p++)
		pk_put(*p);
	for (; *s; s++)
		pk_put(*s);
	pk_newline();
	pk_scroll = 0;
	dirty = true;
}

static void pk_open(void)
{
	if (ti_pk_call.buf == NULL) {
		ti_start(&ti_pk_call, pk_call, sizeof pk_call - 1, TI_UPPER);
		ti_start(&ti_pk_via, pk_via, sizeof pk_via - 1, TI_UPPER);
		ti_start(&ti_pk_line, pk_line, sizeof pk_line - 1, TI_UPPER);
	}
	pk_ask_disc = false;
	pk_scroll = 0;
	scr = S_PKT;
}

static void pk_go_back(void)
{
	if (pk_back_vfo)
		radio_req_vfo(true);
	else
		radio_req_zone_pos(pk_back);
	set_note("BACK");
}

static void pk_tick(void)
{
	packet_view_t v;
	packet_view(&v);
	if (v.state != AX25L_FREE)
		snprintf(pk_peer, sizeof pk_peer, "%s", v.peer);
	if (v.state != pk_state) {
		pk_state = v.state;
		pk_ask_disc = false;
		dirty = true;
	}
	if (v.events != pk_events_seen) {
		char s[32];
		pk_events_seen = v.events;
		switch (v.event) {
		case AX25L_EV_CONNECTED: snprintf(s, sizeof s, "CONNECTED TO %s", pk_peer); break;
		case AX25L_EV_INCOMING:
			snprintf(s, sizeof s, "%s CONNECTED", pk_peer);
			ui_svc_beep(UI_BEEP_MESSAGE);
			break;
		case AX25L_EV_BUSY: snprintf(s, sizeof s, "%s BUSY", pk_peer); break;
		case AX25L_EV_TIMEOUT: snprintf(s, sizeof s, "NO ANSWER"); break;
		default: snprintf(s, sizeof s, "DISCONNECTED"); break;
		}
		pk_say(s);
	}
	char in[96];
	size_t n;
	while ((n = packet_read(in, sizeof in)) != 0) {
		for (size_t i = 0; i < n; i++)
			pk_put(in[i]);
		dirty = true;
	}

	// the PKT channel: there while packet is in use, back once it is not
	const bool active = scr == S_PKT || v.wants_air;
	bool ok;
	if (pk_pos >= 0) {
		const bool there = !V->vfo && V->zone_pos == (uint16_t)pk_pos;
		if (!active) {
			if (there && !heard() && V->state != RS_TX) {
				pk_pos = -1;
				pk_go_back();
			} else if (!there) {
				pk_pos = -1;
			}
		} else if (!there && now - pk_asked > 3000u) {
			pk_pos = -1;	// the user went somewhere else: packet stays on that channel
			pk_gave_up = true;
		}
		ok = there;
	} else {
		const int pos = active && !pk_gave_up && visit_pos < 0 ? find_kind("PKT", NULL, NULL) : -1;
		const bool on_it = pos >= 0 && !V->vfo && V->zone_pos == (uint16_t)pos;
		if (pos >= 0 && !on_it) {
			pk_back = V->zone_pos;
			pk_back_vfo = V->vfo;
			pk_pos = (int16_t)pos;
			pk_asked = now;
			quad = false;
			if (V->vfo)
				radio_req_vfo(false);
			radio_req_zone_pos((uint16_t)pos);
			set_note("TO THE PKT CHANNEL");
			ok = false;
		} else {
			ok = visit_pos < 0;	// on the PKT channel, or there is none: the channel in use
		}
	}
	if (!active)
		pk_gave_up = false;
	packet_set_channel(ok, scr == S_PKT);
}

static void draw_pkt(void)
{
	const bool blink = (now / 400u) & 1u;
	const bool free_ = pk_state == AX25L_FREE;
	const char *st = pk_state == AX25L_CONNECTED ? "CON" : pk_state == AX25L_CONNECTING ? "..." :
		pk_state == AX25L_DISCONNECTING ? "END" : NULL;
	textin_t *ti = free_ ? (pk_field == 0 ? &ti_pk_call : &ti_pk_via) : &ti_pk_line;
	header(free_ ? "PACKET" : pk_peer, st, ti_mode_name(ti));
	int top = 16;
	if (free_) {
		text(TINY, 1, 18, "CALL", pk_field == 0);
		int x = text(SMALL, 28, 16, pk_call, false);
		if (pk_field == 0 && blink)
			fill(x, 27, 6, 1, true);
		text(TINY, 1, 31, "VIA", pk_field == 1);
		x = text(SMALL, 28, 29, pk_via, false);
		if (pk_field == 1 && blink)
			fill(x, 40, 6, 1, true);
		fill(0, 42, W, 1, true);
		top = 45;
	}
	const int bottom = free_ ? H - 12 : H - 26;
	const int rows = (bottom - top) / 9;
	int last = (int)pk_n - 1 - (int)pk_scroll;
	if (pk_cur()[0] == 0 && pk_scroll == 0)
		last--;		// the empty line being filled
	for (int r = rows - 1; r >= 0 && last >= 0; r--, last--)
		text(TINY, 1, top + r * 9, pk_log[(pk_head + (unsigned)last) % PK_LINES], false);
	if (!free_) {
		fill(0, H - 25, W, 1, true);
		const int cols = (W - 8) / 6;
		const int len = (int)strlen(pk_line);
		const char *shown = len > cols ? pk_line + len - cols : pk_line;
		int x = text(SMALL, 1, H - 23, shown, false);
		if (blink && !ti_pending(&ti_pk_line))
			fill(x, H - 13, 6, 1, true);
	}
	footer(free_ ? "UP/DOWN FIELD  MENU = CONNECT" : pk_ask_disc ? "MENU AGAIN = DISCONNECT" :
		pk_line[0] ? "* DEL  # MODE  MENU = SEND" : "UP/DOWN SCROLL  MENU = END");
}

static void key_pkt(const input_event_t *ev)
{
	const uint8_t a = ev->action;
	const int d = digit_of(a);
	const bool free_ = pk_state == AX25L_FREE;
	textin_t *ti = free_ ? (pk_field == 0 ? &ti_pk_call : &ti_pk_via) : &ti_pk_line;
	if (a != ACT_SELECT)
		pk_ask_disc = false;
	if (d >= 0) {
		ti_digit(ti, (uint8_t)d);
		return;
	}
	switch (a) {
	case ACT_CONTEXT: ti->mode = (uint8_t)((ti->mode + 1u) % 3u); ti->key = -1; break;
	case ACT_QUICK:
		if (ev->gesture == GESTURE_LONG)
			ti->buf[0] = 0;
		else
			ti_back(ti);
		break;
	case ACT_NAV_UP:
		if (free_)
			pk_field ^= 1u;
		else if (pk_scroll + 1u < pk_n)
			pk_scroll++;
		break;
	case ACT_NAV_DOWN:
		if (free_)
			pk_field ^= 1u;
		else if (pk_scroll > 0)
			pk_scroll--;
		break;
	case ACT_SELECT:
		if (free_) {
			if (!pk_call[0]) {
				set_note("CALL?");
			} else if (packet_connect(pk_call, pk_via, now)) {
				char s[40];
				snprintf(s, sizeof s, "CONNECTING TO %s", pk_call);
				pk_say(s);
			} else {
				set_note("BAD CALL / NO MY CALL");
			}
		} else if (pk_line[0]) {
			if (packet_send_line(pk_line, now)) {
				for (const char *p = pk_line; *p; p++)
					pk_put(*p);
				pk_put('\n');
				pk_line[0] = 0;
				ti_pk_line.key = -1;
				pk_scroll = 0;
			} else {
				set_note(pk_state == AX25L_CONNECTED ? "WAIT: BUFFER FULL" : "NOT CONNECTED");
			}
		} else if (pk_ask_disc) {
			pk_ask_disc = false;
			packet_disconnect(now);
		} else {
			pk_ask_disc = true;
		}
		break;
	case ACT_BACK:
		if (ti->buf[0] && !free_)
			ti_back(ti);
		else
			scr = S_MAIN;	// a connection stays up
		break;
	default: break;
	}
}
#endif

// --- the Internet: the K5's services through a gateway (K5 SMS "#<parts> <service> <text>" to the call of the zone's
// "GW <call>" channel). The answer comes back in parts, "(1/3) ...", and is put together here ---

#if CONFIG_APRS
typedef struct {
	const char *name, *prefix, *ask;	// ask: the input asked for, NULL none
} net_svc_t;

static const net_svc_t NET_SVC[] = {
	{ "WEATHER", "WX", "PLACE" }, { "NEWS", "NEWS", NULL }, { "WIKIPEDIA", "WIKI", "SEARCH" },
	{ "TIME", "TIME", NULL }, { "SUN + MOON", "SUN", "PLACE" }, { "TRAIN TIMES", "BAHN", "STATION" },
	{ "HOLIDAYS", "FEIERTAG", NULL },
	{ "PING", "PING", "HOST OR IP" }, { "TRACEROUTE", "TRACE", "HOST OR IP" }, { "DNS LOOKUP", "DNS", "HOST" },
	{ "WHOIS", "WHOIS", "DOMAIN" }, { "WEBSITE CHECK", "WEB", "ADDRESS" }, { "PORT CHECK", "PORT", "HOST PORT" },
	{ "GATEWAY IP", "IP", NULL },
	{ "BAND COND.", "SOLAR", NULL }, { "DX CLUSTER", "DXC", NULL }, { "CALLSIGN", "CALL", "CALLSIGN" },
	{ "QTH LOCATOR", "LOC", "PLACE" },
	{ "CALCULATOR", "CALC", "TERM" }, { "CURRENCY", "FX", "100 USD EUR" }, { "CRYPTO", "CRYPTO", "COIN" },
	{ "TELEGRAM", "TG", "MESSAGE" }, { "E-MAIL", "MAIL", "TEXT" },
	{ "HELP", "HELP", NULL },
};

typedef struct {
	const char *name;
	uint8_t first, count;	// in NET_SVC; count 0: the last answer
} net_group_t;

static const net_group_t NET_GROUPS[] = {
	{ "INFO", 0, 7 }, { "NETWORK", 7, 7 }, { "HAM RADIO", 14, 4 }, { "TOOLS", 18, 3 }, { "MESSAGES", 21, 2 },
	{ "HELP", 23, 1 }, { "LAST ANSWER", 0, 0 },
};
#define NET_NGROUPS	(sizeof NET_GROUPS / sizeof NET_GROUPS[0])
#define NET_REQ_PARTS	8u
#define NET_PART_LEN	50
#define NET_WAIT_MS	90000u	// no answer at all
#define NET_QUIET_MS	25000u	// no new part: show what is there
#define NET_REQ_MAX	49	// a K5 SMS

typedef enum { NM_GROUPS, NM_SERVICES, NM_TO, NM_INPUT, NM_WAIT, NM_VIEW } net_mode_t;
static uint8_t net_mode, net_group, net_sel, net_svc;
static char net_gw[CODEPLUG_NAME_LEN + 1], net_to[32], net_in[48];
static textin_t ti_net_to, ti_net_in;
static uint32_t net_asked, net_part_at;
static char net_part[K5SMS_NET_PARTS][NET_PART_LEN + 1];
static uint32_t net_have;	// a bit per part
static uint8_t net_parts;	// the count the gateway gave, 0 none yet
static char net_ans[K5SMS_NET_PARTS * (NET_PART_LEN + 1) + 1];
static uint16_t net_top;	// the first line shown

static bool net_find_gw(void)
{
	return find_kind("GW", NULL, net_gw) >= 0 && net_gw[0] != 0;
}

static void net_join(void)
{
	size_t n = 0;
	net_ans[0] = 0;
	for (uint8_t i = 0; i < net_parts && i < K5SMS_NET_PARTS; i++) {
		const char *s = (net_have >> i) & 1u ? net_part[i] : "[...]";
		n += (size_t)snprintf(net_ans + n, sizeof net_ans - n, "%s%s", n ? " " : "", s);
		if (n >= sizeof net_ans)
			break;
	}
	net_top = 0;
}

static void net_send(void)
{
	char req[64];
	const net_svc_t *s = &NET_SVC[net_svc];
	int n = snprintf(req, sizeof req, "#%u %s", NET_REQ_PARTS, s->prefix);
	if (strcmp(s->prefix, "MAIL") == 0)
		n += snprintf(req + n, sizeof req - (size_t)n, " %s", net_to);
	if (s->ask != NULL && net_in[0])
		snprintf(req + n, sizeof req - (size_t)n, " %s", net_in);
	req[NET_REQ_MAX] = 0;
	if (!net_find_gw()) {
		set_note("NO GW CHANNEL");
		net_mode = NM_SERVICES;
		return;
	}
	bool ok = visit_send(net_gw, req, false);	// sent once the GW channel is tuned
	if (!ok)
		ok = ui_svc_aprs_send_message(net_gw, req, APRS_MSG_K5);
	if (!ok) {
		set_note("NOT SENT");
		net_mode = NM_SERVICES;
		return;
	}
	net_asked = net_part_at = now;
	net_have = 0;
	net_parts = 0;
	net_mode = NM_WAIT;
}

// a message from the gateway since the request: "(i/n) text", or anything else as the whole answer
static bool net_take(const aprs_msg_t *m)
{
	if (!same_ci(m->from, net_gw, strlen(net_gw) + 1u) || (int32_t)(m->ms - net_asked) < 0)
		return false;
	unsigned i = 1, c = 1;
	const char *t = m->text;
	if (t[0] == '(') {
		char *e;
		i = (unsigned)strtoul(t + 1, &e, 10);
		if (*e == '/') {
			c = (unsigned)strtoul(e + 1, &e, 10);
			if (*e == ')') {
				t = e + 1;
				while (*t == ' ')
					t++;
			} else {
				i = c = 1;
				t = m->text;
			}
		} else {
			i = c = 1;
			t = m->text;
		}
	}
	if (i == 0 || c == 0 || i > c || i > K5SMS_NET_PARTS)
		return false;
	net_parts = (uint8_t)(c > K5SMS_NET_PARTS ? K5SMS_NET_PARTS : c);
	if (!((net_have >> (i - 1u)) & 1u)) {
		size_t n = strlen(t);
		if (n > NET_PART_LEN)
			n = NET_PART_LEN;
		memcpy(net_part[i - 1u], t, n);
		net_part[i - 1u][n] = 0;
		net_have |= 1u << (i - 1u);
		net_part_at = now;
	}
	return true;
}

static void net_tick(void)
{
	if (net_mode != NM_WAIT)
		return;
	aprs_msg_t m;
	const uint8_t count = ui_svc_aprs_msg_count();
	for (uint8_t i = 0; i < count; i++)
		if (ui_svc_aprs_msg(i, &m, false) && !m.read && net_take(&m))
			ui_svc_aprs_msg(i, &m, true);	// read here: no unread SMS for it
	const uint32_t all = net_parts >= 32u ? 0xFFFFFFFFu : (1u << net_parts) - 1u;
	if (net_parts != 0 && (net_have & all) == all) {
		net_join();
		net_mode = NM_VIEW;
		ui_svc_beep(UI_BEEP_MESSAGE);
	} else if (net_have != 0 && now - net_part_at > NET_QUIET_MS) {
		net_join();
		net_mode = NM_VIEW;
		set_note("PARTS MISSING");
	} else if (net_have == 0 && now - net_asked > NET_WAIT_MS) {
		net_mode = NM_SERVICES;
		set_note("NO ANSWER");
	}
	dirty = true;
}

// the gateway's parts while waiting: no popup for each
static bool net_quiet(const char *from)
{
	return (net_mode == NM_WAIT || (net_mode == NM_VIEW && scr == S_NET)) &&
	       same_ci(from, net_gw, strlen(net_gw) + 1u);
}

static void net_open(void)
{
	if (ti_net_in.buf == NULL) {
		ti_start(&ti_net_to, net_to, sizeof net_to - 1, TI_LOWER);
		ti_start(&ti_net_in, net_in, sizeof net_in - 1, TI_UPPER);
	}
	if (net_mode != NM_WAIT && net_mode != NM_VIEW) {
		net_mode = NM_GROUPS;
		net_sel = 0;
	}
	scr = S_NET;
}

static void net_rows(const char *const *names, int count, int sel)
{
	const int rows = (H - 16 - 12) / 11;
	const int first = sel >= rows ? sel - rows + 1 : 0;
	for (int r = 0; r < rows && first + r < count; r++) {
		const int y = 16 + r * 11;
		const bool on = first + r == sel;
		if (on)
			fill(0, y - 1, W, 11, true);
		text(SMALL, 2, y - 1, names[first + r], on);
	}
}

static void draw_net(void)
{
	const char *names[8];
	switch (net_mode) {
	case NM_GROUPS:
		header("INTERNET", NULL, net_find_gw() ? net_gw : "NO GW");
		for (unsigned i = 0; i < NET_NGROUPS; i++)
			names[i] = NET_GROUPS[i].name;
		net_rows(names, (int)NET_NGROUPS, net_sel);
		footer("UP/DOWN  MENU = OPEN");
		break;
	case NM_SERVICES: {
		const net_group_t *g = &NET_GROUPS[net_group];
		header(g->name, NULL, NULL);
		for (uint8_t i = 0; i < g->count; i++)
			names[i] = NET_SVC[g->first + i].name;
		net_rows(names, g->count, net_sel);
		footer("UP/DOWN  MENU = ASK");
		break;
	}
	case NM_TO:
	case NM_INPUT: {
		const bool to = net_mode == NM_TO;
		textin_t *ti = to ? &ti_net_to : &ti_net_in;
		header(NET_SVC[net_svc].name, NULL, ti_mode_name(ti));
		text(TINY, 1, 18, to ? "TO" : NET_SVC[net_svc].ask, false);
		const int cols = (W - 2) / 6;
		const int len = (int)strlen(ti->buf);
		for (int r = 0; r < 4 && r * cols <= len; r++) {
			char line[30];
			snprintf(line, (size_t)cols + 1u, "%s", ti->buf + r * cols);
			text(SMALL, 1, 29 + r * 12, line, false);
		}
		if ((now / 400u) & 1u)
			fill(1 + (len % cols) * 6, 29 + (len / cols) * 12 + 11, 6, 1, true);
		footer(to ? "* DEL  # MODE  MENU = NEXT" : "* DEL  # MODE  MENU = ASK");
		break;
	}
	case NM_WAIT: {
		char s[24];
		header(NET_SVC[net_svc].name, NULL, net_gw);
		centered(BIG, 0, W, 40, visit_pending ? "TO GW CHANNEL" : "WAITING", false);
		unsigned got = 0;
		for (unsigned i = 0; i < K5SMS_NET_PARTS; i++)
			got += (net_have >> i) & 1u;
		if (net_parts)
			snprintf(s, sizeof s, "PART %u OF %u", got, (unsigned)net_parts);
		else
			snprintf(s, sizeof s, "%lu S", (unsigned long)((now - net_asked) / 1000u));
		centered(SMALL, 0, W, 64, s, false);
		footer("EXIT = CANCEL");
		break;
	}
	default: {
		header("ANSWER", NULL, net_gw);
		static const char *start[64];
		static uint8_t len[64];
		const int n = wrap(net_ans, 26, start, len, 64);
		const int rows = (H - 16 - 12) / 12;
		if (net_top + rows > n)
			net_top = (uint16_t)(n > rows ? n - rows : 0);
		if (n == 0)
			centered(BIG, 0, W, 50, "EMPTY", false);
		for (int i = 0; i < rows && net_top + i < n; i++) {
			char line[28];
			memcpy(line, start[net_top + i], len[net_top + i]);
			line[len[net_top + i]] = 0;
			text(SMALL, 1, 16 + i * 12, line, false);
		}
		footer("UP/DOWN SCROLL  EXIT = BACK");
		break;
	}
	}
}

static void key_net(const input_event_t *ev)
{
	const uint8_t a = ev->action;
	const bool up = a == ACT_NAV_UP || (a == ACT_ENC_STEP && ev->value < 0);
	const bool down = a == ACT_NAV_DOWN || (a == ACT_ENC_STEP && ev->value > 0);
	switch (net_mode) {
	case NM_GROUPS:
	case NM_SERVICES: {
		const int count = net_mode == NM_GROUPS ? (int)NET_NGROUPS : NET_GROUPS[net_group].count;
		const int d = digit_of(a);
		if (up)
			net_sel = (uint8_t)((net_sel + count - 1) % count);
		else if (down)
			net_sel = (uint8_t)((net_sel + 1) % count);
		else if (d >= 1 && d <= count)
			net_sel = (uint8_t)(d - 1);
		else if (a == ACT_BACK) {
			if (net_mode == NM_GROUPS) {
				scr = S_MAIN;
			} else {
				net_sel = net_group;
				net_mode = NM_GROUPS;
			}
			break;
		}
		if (a != ACT_SELECT && !(d >= 1 && d <= count))
			break;
		if (net_mode == NM_GROUPS) {
			net_group = net_sel;
			net_sel = 0;
			if (NET_GROUPS[net_group].count == 0) {
				net_mode = NM_VIEW;
				net_top = 0;
			} else {
				net_mode = NM_SERVICES;
			}
		} else {
			net_svc = (uint8_t)(NET_GROUPS[net_group].first + net_sel);
			net_in[0] = 0;
			if (strcmp(NET_SVC[net_svc].prefix, "MAIL") == 0)
				net_mode = NM_TO;
			else if (NET_SVC[net_svc].ask != NULL)
				net_mode = NM_INPUT;
			else
				net_send();
		}
		break;
	}
	case NM_TO:
	case NM_INPUT: {
		textin_t *ti = net_mode == NM_TO ? &ti_net_to : &ti_net_in;
		const int d = digit_of(a);
		if (d >= 0)
			ti_digit(ti, (uint8_t)d);
		else if (a == ACT_CONTEXT) {
			ti->mode = (uint8_t)((ti->mode + 1u) % 3u);
			ti->key = -1;
		} else if (a == ACT_QUICK) {
			if (ev->gesture == GESTURE_LONG)
				ti->buf[0] = 0;
			else
				ti_back(ti);
		} else if (a == ACT_SELECT) {
			if (!ti->buf[0])
				set_note("TYPE SOMETHING");
			else if (net_mode == NM_TO)
				net_mode = NM_INPUT;
			else
				net_send();
		} else if (a == ACT_BACK) {
			if (ti->buf[0])
				ti_back(ti);
			else
				net_mode = net_mode == NM_INPUT && strcmp(NET_SVC[net_svc].prefix, "MAIL") == 0 ? NM_TO :
					NM_SERVICES;
		}
		break;
	}
	case NM_WAIT:
		if (a == ACT_BACK) {
			net_mode = NM_SERVICES;
			set_note("CANCELLED");
		}
		break;
	default:
		if (up && net_top > 0)
			net_top--;
		else if (down)
			net_top++;	// draw_net stops it at the end
		else if (a == ACT_BACK || a == ACT_SELECT) {
			net_mode = NM_GROUPS;
			net_sel = 0;
		}
		break;
	}
}
#endif

// --- the K5's functions on the main screen ---

#define F_TWICE_MS	600u	// # twice within this: the key lock

static uint32_t fn_at;		// when F (#) was pressed

static const uint16_t BURST_MS[] = { 500, 1000, 2000, 3000 };
static const char *const N_BURST[] = { "0.5 S", "1 S", "2 S", "3 S" };
// The VFO's repeater shift in kHz, 0 = by band (600 kHz on 2 m, 7.6 MHz on 70 cm)
static const uint16_t OFFSET_KHZ[] = { 0, 600, 1600, 5000, 7600, 9400, 10000 };
static const char *const N_OFFSET[] = { "BY BAND", "0.6 MHZ", "1.6 MHZ", "5 MHZ", "7.6 MHZ", "9.4 MHZ", "10 MHZ" };
#define OFFSETS		((uint8_t)(sizeof OFFSET_KHZ / sizeof OFFSET_KHZ[0]))

static uint8_t st_byte(size_t off, uint8_t n) { uint8_t v = (uint8_t)settings_read_field(off, 1u); return v < n ? v : 0u; }

static uint32_t offset_hz(uint32_t rx_hz)
{
	const uint16_t k = OFFSET_KHZ[st_byte(ST_OFF(mallu_offset), OFFSETS)];
	return k != 0 ? (uint32_t)k * 1000u : rx_hz < 300000000u ? 600000u : 7600000u;
}

// The VFO's shift: 0 none, 1 up, 2 down
static uint8_t shift_dir(void)
{
	const channel_t *c = &V->ch;
	return c->tx_hz == 0 || c->tx_hz == c->rx_hz ? 0u : c->tx_hz > c->rx_hz ? 1u : 2u;
}

static void shift_set(uint8_t dir)
{
	if (!V->vfo) {
		set_note("SHIFT: IN VFO ONLY (F 3)");
		return;
	}
	const uint32_t rx = V->ch.rx_hz, off = offset_hz(rx);
	radio_req_vfo_tx(dir == 1u ? rx + off : dir == 2u && rx > off ? rx - off : 0u);
	set_note(dir == 1u ? "SHIFT +" : dir == 2u ? "SHIFT -" : "SIMPLEX");
}

static void reverse(void)
{
	if (!V->split_ok) {
		set_note("NO SHIFT - NOTHING TO REVERSE");
		return;
	}
	const bool on = V->split != RADIO_SPLIT_REVERSE;
	radio_req_split(on ? RADIO_SPLIT_REVERSE : RADIO_SPLIT_OFF);
	set_note(on ? "REVERSE ON" : "REVERSE OFF");
}

// The K5's band key: the VFO to the next band, at the A-D frequency that is there, else the band's default
static void next_band(void)
{
	if (!V->vfo) {
		set_note("BAND: IN VFO ONLY (F 3)");
		return;
	}
	const bool two_m = V->ch.rx_hz < 300000000u;
	uint32_t hz = two_m ? QV_DEFAULT[2] : QV_DEFAULT[0];
	for (uint8_t i = 0; i < 4; i++) {
		if ((qv[i] < 300000000u) != two_m) {
			hz = qv[i];
			break;
		}
	}
	radio_req_vfo_set(hz);
	set_note(two_m ? "BAND 70 CM" : "BAND 2 M");
}

static void burst(void)
{
	if (is_dmr()) {
		set_note("1750 HZ: FM ONLY");
		return;
	}
#if CONFIG_FM_TX_TONES
	radio_req_tone_burst(true, BURST_MS[st_byte(ST_OFF(mallu_burst), 4u)]);
	set_note("1750 HZ");
#endif
}

static radio_settings_t rs;	// the radio core's settings, read again for each change (static: off the stack)
static zone_op_t zop;		// a zone change for the storage job (static: off the stack)

static void vox_toggle(void)
{
#if CONFIG_VOX
	radio_get_settings(&rs);
	const bool on = rs.vox == RADIO_VOX_OFF;
	set_note(!ui_svc_vox(on) ? "NO VOX ON THIS RADIO" : on ? "VOX ON" : "VOX OFF");
#else
	set_note("NO VOX IN THIS BUILD");
#endif
}

// The K5's channel save (its side key): the VFO becomes a new channel at the end of the zone, a channel keeps its
// temporary changes
static void save_channel(void)
{
	if (!V->vfo) {
		set_note(V->temporary ? (ui_svc_save_channel() ? "CHANNEL SAVED" : "CAN'T SAVE NOW") : "NOTHING TO SAVE");
		return;
	}
	const uint16_t num = codeplug_free_channel();
	if (num == 0 || !codeplug_zone(V->zone_index, &pz) || pz.count >= CODEPLUG_ZONE_MAX) {
		set_note("NO ROOM FOR A CHANNEL");
		return;
	}
	memset(&zop, 0, sizeof zop);
	zop.kind = ZONE_OP_ADD_NEW;
	zop.zone = V->zone_index;
	zop.pos = pz.count;
	zop.channel = num;
	zop.ch = V->ch;
	fmt_freq(zop.ch.name, sizeof zop.ch.name, V->ch.rx_hz);
	char t[32];
	snprintf(t, sizeof t, ui_svc_zone_edit(&zop) ? "SAVED AS CH%03u" : "CAN'T SAVE NOW", (unsigned)(pz.count + 1u));
	set_note(t);
}

// --- settings: the K5's three columns, Groups | Setting | Config ---

typedef enum {
	I_MODE, I_POWER, I_SQL, I_BW, I_STEP, I_TOT, I_MIC, I_RXTONE, I_TXTONE,
	I_CC, I_TS, I_HEARALL, I_MYID, I_PROFILE, I_MSGFMT, I_PERMIT, I_REPLY,
	I_K5RX, I_K5SPEED, I_K5DIGI, I_K5OTHERS, I_VIA, I_K5MODE, I_FSKINV, I_FSKORDER,
	I_PAGER, I_RIC1, I_RIC2,
	I_BEACON, I_APRSRX, I_SSID, I_SENDNOW,
	I_BRIGHT, I_LIGHT,
	I_BEEP, I_BEEPVOL,
	I_SAVER, I_AUTOOFF,
	I_VERSION, I_BATTERY,
	I_OFFSET, I_DIR, I_REVERSE, I_BURST, I_CHSAVE, I_CHDEL,
	I_TXLOCK, I_BCL, I_ROGER, I_DW, I_VOX, I_VOXLVL, I_SMSBEEP, I_BATSHOW, I_BOOT,
	I_KEYLOCK, I_RXINFO, I_DATARX, I_RESET,
	I_COUNT
} item_t;

static const char *const ITEM_NAMES[I_COUNT] = {
	"Mode", "TX power", "Squelch", "Bandwidth", "VFO step", "TX timeout", "Mic gain", "RX tone", "TX tone",
	"Color code", "Timeslot", "Hear all", "My ID", "ID profile", "SMS format", "TX permit", "Reply win",
	"K5 receive", "K5 speed", "Digipeater", "For others", "Call via", "K5 mode", "FSK invert", "FSK order",
	"Pager", "RIC 1", "RIC 2",
	"Beacon", "APRS RX", "SSID", "Send now",
	"Brightness", "Light off",
	"Key beep", "Beep vol",
	"Saver", "Auto off",
	"Version", "Battery",
	"Offset", "Shift", "Reverse", "1750 Hz", "Save", "Delete",
	"TX lock", "Busy lock", "Roger", "Dual watch", "VOX", "VOX level", "SMS beep", "Battery", "Boot text",
	"Key lock", "RX signal", "Data RX", "Reset all",
};

typedef struct {
	const char *name;
	uint8_t count;
	uint8_t items[9];
} group_t;

// The K5's groups, in its order, with the DMR, APRS and pager ones of this radio

static const group_t GROUPS[] = {
	{ "Repeater", 6, { I_OFFSET, I_DIR, I_REVERSE, I_RXTONE, I_TXTONE, I_BURST } },
	{ "Channel", 2, { I_CHSAVE, I_CHDEL } },
	{ "Radio", 9, { I_MODE, I_POWER, I_BW, I_STEP, I_TXLOCK, I_BCL, I_ROGER, I_DW, I_TOT } },
	{ "Audio", 6, { I_SQL, I_MIC, I_VOX, I_VOXLVL, I_BEEP, I_BEEPVOL } },
	{ "DMR", 8, { I_CC, I_TS, I_HEARALL, I_MYID, I_PROFILE, I_MSGFMT, I_PERMIT, I_REPLY } },
	{ "Display", 4, { I_BRIGHT, I_LIGHT, I_BATSHOW, I_BOOT } },
#if CONFIG_APRS
	{ "SMS", 9, { I_K5RX, I_K5MODE, I_K5SPEED, I_K5DIGI, I_K5OTHERS, I_VIA, I_FSKINV, I_FSKORDER, I_SMSBEEP } },
	{ "APRS", 4, { I_BEACON, I_APRSRX, I_SSID, I_SENDNOW } },
#endif
#if CONFIG_APRS_RX
	{ "Pager", 3, { I_PAGER, I_RIC1, I_RIC2 } },
#endif
	{ "System", 8, { I_KEYLOCK, I_SAVER, I_AUTOOFF, I_RXINFO, I_DATARX, I_RESET, I_VERSION, I_BATTERY } },
};
#define GROUP_COUNT	(sizeof GROUPS / sizeof GROUPS[0])

static uint8_t m_group, m_item, m_col;
static uint8_t profile_slot;

static const int16_t V_STEP[] = { 0, 250, 500, 625, 1000, 1250, 2000, 2500, 5000, 10000 };
static const char *const N_STEP[] = { "AUTO", "2.5K", "5K", "6.25K", "10K", "12.5K", "20K", "25K", "50K", "100K" };
static const int16_t V_TOT[] = { 0, 30, 60, 120, 180, 300, 600 };
static const char *const N_TOT[] = { "OFF", "30 S", "1 MIN", "2 MIN", "3 MIN", "5 MIN", "10 MIN" };
static const int16_t V_LIGHT[] = { 5, 10, 30, 60, 120, -10, -30, -60, -120, 0 };
static const char *const N_LIGHT[] = { "5S/20S", "10S/40S", "30S/2M", "1M/4M", "2M/8M", "DIM 10S", "DIM 30S",
	"DIM 1M", "DIM 2M", "ALWAYS" };
static const int16_t V_AUTOOFF[] = { 0, 30, 60, 120 };
static const char *const N_AUTOOFF[] = { "OFF", "30 MIN", "1 H", "2 H" };
static const int16_t V_MSGFMT[] = { 255, 2, 1, 0 };
static const char *const N_MSGFMT[] = { "AUTO", "IP", "SHORT", "TMS" };
static const char *const N_SPEED[] = { "NORMAL", "FAST", "SLOW" };
static const int16_t V_KEYLOCK[] = { 0, 10, 30, 60, 120, 300 };
static const char *const N_KEYLOCK[] = { "OFF", "10 S", "30 S", "1 MIN", "2 MIN", "5 MIN" };
static const char *const N_BCL[] = { "OFF", "CARRIER", "TONE" };
static bool confirm_del, confirm_reset;	// Channel > Delete, System > Reset all: MENU twice
// CTCSS tones, Hz x 10
static const uint16_t CTCSS[] = { 670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072, 1109,
	1148, 1188, 1230, 1273, 1318, 1365, 1413, 1462, 1500, 1567, 1598, 1622, 1655, 1679, 1713, 1738, 1773, 1799, 1835,
	1862, 1899, 1928, 1966, 1995, 2035, 2065, 2107, 2181, 2257, 2291, 2336, 2418, 2503, 2541 };
#define CTCSS_N		((int)(sizeof CTCSS / sizeof CTCSS[0]))

static int list_index(const int16_t *v, int n, int32_t x)
{
	for (int i = 0; i < n; i++)
		if (v[i] == x)
			return i;
	return 0;
}

static int32_t list_step(const int16_t *v, int n, int32_t x, int dir)
{
	int i = list_index(v, n, x) + dir;
	if (i < 0)
		i = n - 1;
	if (i >= n)
		i = 0;
	return v[i];
}

static void set(uint8_t id, int32_t v)
{
	if (ui_svc_setting_set(id, v))
		ui_svc_apply(id, v);
	if (id == UI_SET_BRIGHTNESS)
		brightness = (uint8_t)v;
}

static int32_t clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static const char *on_off(bool b) { return b ? "ON" : "OFF"; }

static void item_value(uint8_t it, char *out, size_t n)
{
	const channel_t *c = &V->ch;
#if CONFIG_APRS
	aprs_cfg_t a;
	ui_svc_aprs_cfg(&a);
#endif
	out[0] = 0;
	switch (it) {
	case I_MODE: snprintf(out, n, "%s", mode_name(c->mode)); break;
	case I_POWER: snprintf(out, n, "%s", board_power_name(V->power, c->tx_hz)); break;
	case I_SQL: snprintf(out, n, "%u", (unsigned)V->squelch); break;
	case I_BW: snprintf(out, n, "%s", c->bw == RADIO_BW_25K ? "25K" : "12.5K"); break;
	case I_STEP:
		snprintf(out, n, "%s", N_STEP[list_index(V_STEP, (int)(sizeof V_STEP / sizeof V_STEP[0]),
			ui_svc_setting_get(UI_SET_VFO_STEP))]);
		break;
	case I_TOT: snprintf(out, n, "%s", N_TOT[list_index(V_TOT, 7, ui_svc_setting_get(UI_SET_TOT_S))]); break;
	case I_MIC: snprintf(out, n, "%ld", (long)ui_svc_setting_get(UI_SET_MIC_GAIN)); break;
	case I_RXTONE: fmt_tone(out, n, &c->rx_tone); break;
	case I_TXTONE: fmt_tone(out, n, &c->tx_tone); break;
	case I_CC: snprintf(out, n, "%u", (unsigned)V->dmr.cc); break;
	case I_TS: snprintf(out, n, "TS%u", (unsigned)V->dmr.ts); break;
	case I_HEARALL: snprintf(out, n, "%s", on_off(V->dmr.hear_all_latch)); break;
	case I_MYID: snprintf(out, n, "%lu", (unsigned long)V->dmr.own_id); break;
	case I_PROFILE: {
		uint32_t id = 0;
		char call[CODEPLUG_RADIO_NAME_LEN + 1];
		if (ui_svc_id_profile_get(profile_slot, &id, call) && id != 0)
			snprintf(out, n, "%u %s", (unsigned)profile_slot + 1u, call[0] ? call : "-");
		else
			snprintf(out, n, "%u EMPTY", (unsigned)profile_slot + 1u);
		break;
	}
	case I_MSGFMT: snprintf(out, n, "%s", N_MSGFMT[list_index(V_MSGFMT, 4, ui_svc_setting_get(UI_SET_MSG_FORMAT))]); break;
	case I_PERMIT: snprintf(out, n, "%s", on_off(ui_svc_setting_get(UI_SET_TALK_PERMIT) != 0)); break;
	case I_REPLY: snprintf(out, n, "%ld S", (long)ui_svc_setting_get(UI_SET_REPLY_S)); break;
#if CONFIG_APRS
	case I_K5RX: snprintf(out, n, "%s", on_off(a.k5sms)); break;
	case I_K5SPEED: snprintf(out, n, "%s", N_SPEED[(a.k5_flags & K5SMS_OPT_SPEED) % 3u]); break;
	case I_K5DIGI: snprintf(out, n, "%s", on_off(a.k5_flags & K5SMS_OPT_DIGI)); break;
	case I_K5OTHERS: snprintf(out, n, "%s", on_off(a.k5_flags & K5SMS_OPT_OTHERS)); break;
	case I_K5MODE: snprintf(out, n, "%s", (a.k5_flags & K5SMS_OPT_FSK) ? "FSK" : "DTMF"); break;
	case I_FSKINV: snprintf(out, n, "%s", on_off(a.k5_flags & K5SMS_OPT_FSKINV)); break;
	case I_FSKORDER: snprintf(out, n, "%u", (unsigned)((a.k5_flags & K5SMS_OPT_FSKORDER) >> 6) + 1u); break;
	case I_VIA: snprintf(out, n, "%s", via_aprs ? "APRS" : "K5 SMS"); break;
	case I_BEACON: snprintf(out, n, "%s", on_off(a.tx_on)); break;
	case I_APRSRX: snprintf(out, n, "%s", on_off(a.rx_on)); break;
	case I_SSID: snprintf(out, n, "%u", (unsigned)a.ssid); break;
	case I_SENDNOW: snprintf(out, n, "MENU"); break;
#endif
#if CONFIG_APRS_RX
	case I_PAGER: snprintf(out, n, "%s", on_off(pager_on())); break;
	case I_RIC1:
	case I_RIC2: {
		uint32_t r = ric_get(it == I_RIC2);
		if (r)
			snprintf(out, n, "%lu", (unsigned long)r);
		else
			snprintf(out, n, "OFF");
		break;
	}
#endif
	case I_BRIGHT: snprintf(out, n, "%u%%", (unsigned)brightness); break;
	case I_LIGHT: snprintf(out, n, "%s", N_LIGHT[list_index(V_LIGHT, 10, ui_svc_setting_get(UI_SET_BACKLIGHT_S))]); break;
	case I_BEEP: snprintf(out, n, "%s", on_off(ui_svc_setting_get(UI_SET_KEY_TONES) != 0)); break;
	case I_BEEPVOL: snprintf(out, n, "%ld", (long)ui_svc_setting_get(UI_SET_TONE_VOLUME)); break;
	case I_SAVER: snprintf(out, n, "%s", on_off(ui_svc_setting_get(UI_SET_BATTERY_SAVER) != 0)); break;
	case I_AUTOOFF: snprintf(out, n, "%s", N_AUTOOFF[list_index(V_AUTOOFF, 4, ui_svc_setting_get(UI_SET_AUTO_OFF_MIN))]); break;
	case I_VERSION: snprintf(out, n, "%s", RFOUNDRY_RELEASE[0] ? RFOUNDRY_RELEASE : "MALLU"); break;
	case I_BATTERY: snprintf(out, n, "%u%%", (unsigned)V->battery_pct); break;
	case I_OFFSET: snprintf(out, n, "%s", N_OFFSET[st_byte(ST_OFF(mallu_offset), OFFSETS)]); break;
	case I_DIR: snprintf(out, n, "%s", !V->vfo ? "CHANNEL" : shift_dir() == 1u ? "+" : shift_dir() == 2u ? "-" : "OFF"); break;
	case I_REVERSE: snprintf(out, n, "%s", on_off(V->split == RADIO_SPLIT_REVERSE)); break;
	case I_BURST: snprintf(out, n, "%s", N_BURST[st_byte(ST_OFF(mallu_burst), 4u)]); break;
	case I_CHSAVE: snprintf(out, n, "%s", V->vfo ? "MENU = NEW" : "MENU"); break;
	case I_CHDEL: snprintf(out, n, "%s", V->vfo ? "IN VFO" : confirm_del ? "SURE? MENU" : "MENU"); break;
	case I_RESET: snprintf(out, n, "%s", confirm_reset ? "SURE? MENU" : "MENU"); break;
	case I_TXLOCK: radio_get_settings(&rs); snprintf(out, n, "%s", on_off(rs.tx_inhibit)); break;
	case I_BCL: radio_get_settings(&rs); snprintf(out, n, "%s", N_BCL[rs.bcl % 3u]); break;
	case I_ROGER: radio_get_settings(&rs); snprintf(out, n, "%s", on_off(rs.roger_beep)); break;
	case I_DW: snprintf(out, n, "%s", on_off(dw)); break;
	case I_VOX: radio_get_settings(&rs); snprintf(out, n, "%s", on_off(rs.vox != RADIO_VOX_OFF)); break;
	case I_VOXLVL: radio_get_settings(&rs); snprintf(out, n, "%u", (unsigned)rs.vox_level); break;
	case I_SMSBEEP: snprintf(out, n, "%s", on_off(ui_svc_setting_get(UI_SET_MESSAGE_TONE) != 0)); break;
	case I_BATSHOW:
		snprintf(out, n, "%s", (settings_read_field(ST_OFF(mallu_flags), 1u) & SETTINGS_MALLU_BATT_PCT) ? "PERCENT" : "VOLT");
		break;
	case I_BOOT:
		snprintf(out, n, "%s", on_off(!(settings_read_field(ST_OFF(mallu_flags), 1u) & SETTINGS_MALLU_NO_BOOT)));
		break;
	case I_KEYLOCK: snprintf(out, n, "%s", N_KEYLOCK[list_index(V_KEYLOCK, 6, ui_svc_setting_get(UI_SET_AUTO_LOCK_S))]); break;
	case I_RXINFO: snprintf(out, n, "%d N%u", V->rssi_dbm, (unsigned)V->noise); break;
	case I_DATARX: {
#if CONFIG_APRS
		k5sms_view_t k;
		k5sms_get_view(&k);
		snprintf(out, n, "P%lu B%lu M%lu", (unsigned long)k.rx_packets, (unsigned long)k.rx_bad, (unsigned long)k.rx_msgs);
#else
		snprintf(out, n, "-");
#endif
		break;
	}
	default: break;
	}
}

static void flag_toggle(uint8_t bit)
{
	uint8_t f = (uint8_t)(settings_read_field(ST_OFF(mallu_flags), 1u) ^ bit);
	st_put(ST_OFF(mallu_flags), &f, 1);
}

static void byte_step(size_t off, uint8_t count, int dir)
{
	uint8_t v = (uint8_t)((st_byte(off, count) + count + (dir > 0 ? 1u : count - 1u)) % count);
	st_put(off, &v, 1);
}

static int tone_index(const subtone_t *t)
{
	if (t->type != TONE_CTCSS)
		return -1;
	for (int i = 0; i < CTCSS_N; i++)
		if (CTCSS[i] == t->value)
			return i;
	return -1;
}

static void item_change(uint8_t it, int dir)
{
	const channel_t *c = &V->ch;
#if CONFIG_APRS
	aprs_cfg_t a;
	ui_svc_aprs_cfg(&a);
	bool aprs_changed = true;
#endif
	switch (it) {
	case I_MODE: set_mode(c->mode == RADIO_MODE_DMR ? RADIO_MODE_FM : RADIO_MODE_DMR); break;
	case I_POWER: radio_req_power((int8_t)dir); break;
	case I_SQL: radio_req_squelch((int8_t)dir); break;
	case I_BW: radio_req_bandwidth(c->bw == RADIO_BW_25K ? RADIO_BW_12K5 : RADIO_BW_25K); break;
	case I_STEP:
		set(UI_SET_VFO_STEP, list_step(V_STEP, (int)(sizeof V_STEP / sizeof V_STEP[0]),
			ui_svc_setting_get(UI_SET_VFO_STEP), dir));
		break;
	case I_TOT: set(UI_SET_TOT_S, list_step(V_TOT, 7, ui_svc_setting_get(UI_SET_TOT_S), dir)); break;
	case I_MIC: set(UI_SET_MIC_GAIN, clamp(ui_svc_setting_get(UI_SET_MIC_GAIN) + dir, 0, 10)); break;
	case I_RXTONE:
	case I_TXTONE: {
		const subtone_t *cur = it == I_RXTONE ? &c->rx_tone : &c->tx_tone;
		int i = tone_index(cur) + dir;	// -1 = off
		if (i < -1)
			i = CTCSS_N - 1;
		if (i >= CTCSS_N)
			i = -1;
		subtone_t t = { .type = i < 0 ? TONE_NONE : TONE_CTCSS, .value = i < 0 ? 0 : CTCSS[i] };
		radio_req_tone(it == I_RXTONE ? RADIO_TONE_RX : RADIO_TONE_TX, t);
		break;
	}
	case I_CC: ui_svc_dmr_color_code((uint8_t)((V->dmr.cc + 16 + dir) % 16)); break;
	case I_TS: ui_svc_dmr_timeslot(V->dmr.ts == 1 ? 2 : 1); break;
	case I_HEARALL: ui_svc_hear_all(!V->dmr.hear_all_latch); break;
	case I_PROFILE: profile_slot = (uint8_t)((profile_slot + 6 + dir) % 6); break;
	case I_MSGFMT: set(UI_SET_MSG_FORMAT, list_step(V_MSGFMT, 4, ui_svc_setting_get(UI_SET_MSG_FORMAT), dir)); break;
	case I_PERMIT: set(UI_SET_TALK_PERMIT, !ui_svc_setting_get(UI_SET_TALK_PERMIT)); break;
	case I_REPLY: set(UI_SET_REPLY_S, clamp(ui_svc_setting_get(UI_SET_REPLY_S) + dir, 0, 30)); break;
#if CONFIG_APRS
	case I_K5RX: a.k5sms = !a.k5sms; break;
	case I_K5SPEED: {
		uint8_t s = (uint8_t)(((a.k5_flags & K5SMS_OPT_SPEED) + 3u + (unsigned)(dir > 0 ? 1 : 2)) % 3u);
		a.k5_flags = (uint8_t)((a.k5_flags & ~K5SMS_OPT_SPEED) | s);
		break;
	}
	case I_K5DIGI: a.k5_flags ^= K5SMS_OPT_DIGI; break;
	case I_K5OTHERS: a.k5_flags ^= K5SMS_OPT_OTHERS; break;
	case I_K5MODE: a.k5_flags ^= K5SMS_OPT_FSK; break;
	case I_FSKINV: a.k5_flags ^= K5SMS_OPT_FSKINV; break;
	case I_FSKORDER: {
		uint8_t o = (uint8_t)((((a.k5_flags & K5SMS_OPT_FSKORDER) >> 6) + 4u + (unsigned)(dir > 0 ? 1 : 3)) % 4u);
		a.k5_flags = (uint8_t)((a.k5_flags & ~K5SMS_OPT_FSKORDER) | (o << 6));
		break;
	}
	case I_VIA: via_aprs = !via_aprs; aprs_changed = false; break;
	case I_BEACON: a.tx_on = !a.tx_on; break;
	case I_APRSRX: a.rx_on = !a.rx_on; break;
	case I_SSID: a.ssid = (uint8_t)((a.ssid + 16 + dir) % 16); break;
	case I_SENDNOW: aprs_changed = false; break;
#endif
#if CONFIG_APRS_RX
	case I_PAGER: pager_onoff(!pager_on()); break;
	case I_RIC1:
	case I_RIC2: ric_set(it == I_RIC2, ric_get(it == I_RIC2) + (uint32_t)(int32_t)dir); break;
#endif
	case I_BRIGHT: set(UI_SET_BRIGHTNESS, clamp(brightness + dir * 10, 10, 100)); break;
	case I_LIGHT: set(UI_SET_BACKLIGHT_S, list_step(V_LIGHT, 10, ui_svc_setting_get(UI_SET_BACKLIGHT_S), dir)); break;
	case I_BEEP: set(UI_SET_KEY_TONES, !ui_svc_setting_get(UI_SET_KEY_TONES)); break;
	case I_BEEPVOL: set(UI_SET_TONE_VOLUME, clamp(ui_svc_setting_get(UI_SET_TONE_VOLUME) + dir, 0, 10)); break;
	case I_SAVER: set(UI_SET_BATTERY_SAVER, !ui_svc_setting_get(UI_SET_BATTERY_SAVER)); break;
	case I_AUTOOFF: set(UI_SET_AUTO_OFF_MIN, list_step(V_AUTOOFF, 4, ui_svc_setting_get(UI_SET_AUTO_OFF_MIN), dir)); break;
	case I_OFFSET: byte_step(ST_OFF(mallu_offset), OFFSETS, dir); break;
	case I_DIR: shift_set((uint8_t)((shift_dir() + (dir > 0 ? 1u : 2u)) % 3u)); break;
	case I_REVERSE: reverse(); break;
	case I_BURST: byte_step(ST_OFF(mallu_burst), 4u, dir); break;
	case I_TXLOCK: radio_get_settings(&rs); rs.tx_inhibit = !rs.tx_inhibit; radio_set_settings(&rs); break;
	case I_BCL: radio_get_settings(&rs); rs.bcl = (uint8_t)((rs.bcl + (dir > 0 ? 1u : 2u)) % 3u); radio_set_settings(&rs); break;
	case I_ROGER: radio_get_settings(&rs); rs.roger_beep = !rs.roger_beep; radio_set_settings(&rs); break;
	case I_DW: dw_set(!dw); break;
	case I_VOX: vox_toggle(); break;
	case I_VOXLVL:
		radio_get_settings(&rs);
		rs.vox_level = (uint8_t)clamp(rs.vox_level + dir, 1, 10);
		radio_set_settings(&rs);
		break;
	case I_SMSBEEP: set(UI_SET_MESSAGE_TONE, !ui_svc_setting_get(UI_SET_MESSAGE_TONE)); break;
	case I_BATSHOW: flag_toggle(SETTINGS_MALLU_BATT_PCT); break;
	case I_BOOT: flag_toggle(SETTINGS_MALLU_NO_BOOT); break;
	case I_KEYLOCK: set(UI_SET_AUTO_LOCK_S, list_step(V_KEYLOCK, 6, ui_svc_setting_get(UI_SET_AUTO_LOCK_S), dir)); break;
	default:
#if CONFIG_APRS
		aprs_changed = false;
#endif
		break;
	}
#if CONFIG_APRS
	if (aprs_changed && it >= I_K5RX && it <= I_SSID)
		ui_svc_aprs_set_cfg(&a);
#endif
}

// MENU on a value: the ones that do something
static void item_act(uint8_t it)
{
	switch (it) {
	case I_PROFILE: {
		uint32_t id = 0;
		char call[CODEPLUG_RADIO_NAME_LEN + 1];
		if (ui_svc_id_profile_get(profile_slot, &id, call) && id != 0)
			set_note(ui_svc_id_profile_use(id, call) ? "ID IN USE" : "ID NOT SET");
		else
			set_note("PROFILE EMPTY");
		break;
	}
#if CONFIG_APRS
	case I_SENDNOW: set_note(ui_svc_aprs_send_now() ? "BEACON SENT" : "APRS OFF"); break;
#endif
	case I_CHSAVE: save_channel(); break;
	case I_CHDEL:
		if (V->vfo)
			break;
		if (!confirm_del) {
			confirm_del = true;
			return;
		}
		confirm_del = false;
		memset(&zop, 0, sizeof zop);
		zop.kind = ZONE_OP_REMOVE;
		zop.zone = V->zone_index;
		zop.pos = V->zone_pos;
		set_note(ui_svc_zone_edit(&zop) ? "CHANNEL DELETED" : "CAN'T DELETE NOW");
		break;
	case I_RESET:
		if (!confirm_reset) {
			confirm_reset = true;
			return;
		}
		confirm_reset = false;
		set_note(ui_svc_factory_reset() ? "RESETTING" : "CAN'T RESET NOW");
		break;
	default: break;
	}
}

// read-only rows: no column 2
static bool item_fixed(uint8_t it)
{
	return it == I_MYID || it == I_VERSION || it == I_BATTERY || it == I_RXINFO || it == I_DATARX;
}

static void cell(int x, int w, int row, const char *s, bool sel)
{
	const int y = 26 + row * 11;
	if (sel)
		fill(x, y - 1, w, 11, true);
	char fit[16];
	gfx_text_fit(TINY, s, w - 3, fit, sizeof fit);
	text(TINY, x + 2, y + 1, fit, sel);
}

static void draw_menu(void)
{
	const int c0 = 0, w0 = 44, c1 = 46, w1 = 56, c2 = 104, w2 = W - 104;
	const int rows = (H - 26 - 2) / 11;
	char v[24];
	const group_t *g = &GROUPS[m_group];

	centered(SMALL, 0, W, 0, "SETTINGS", false);
	fill(0, 12, W, 2, true);
	fill(c1 - 2, 14, 2, H - 14, true);
	fill(c2 - 2, 14, 2, H - 14, true);
	static const char *const TITLES[] = { "Groups", "Setting", "Config" };
	const int cx[] = { c0, c1, c2 }, cw[] = { w0, w1, w2 };
	for (int i = 0; i < 3; i++) {
		centered(TINY, cx[i], cw[i], 15, TITLES[i], m_col == i);
		fill(cx[i], 24, cw[i], 1, true);
	}
	const unsigned fg = m_group >= (unsigned)rows ? m_group - (unsigned)rows + 1u : 0u;
	for (unsigned i = fg; i < GROUP_COUNT && i < fg + (unsigned)rows; i++)
		cell(c0, w0, (int)(i - fg), GROUPS[i].name, i == m_group);
	const unsigned first = m_item >= (unsigned)rows ? m_item - (unsigned)rows + 1u : 0u;
	for (unsigned i = first; i < g->count && i < first + (unsigned)rows; i++) {
		const int row = (int)(i - first);
		cell(c1, w1, row, ITEM_NAMES[g->items[i]], m_col >= 1 && i == m_item);
		item_value(g->items[i], v, sizeof v);
		cell(c2, w2, row, v, m_col == 2 && i == m_item);
	}
}

// --- keys ---

static void open_list(screen_t s)
{
	list_sel = 0;
	scr = s;
	if (s == S_CONTACTS) {
		list_count = count_contacts();
		uint16_t idx = V->ch.contact;
		if (idx > 0 && idx <= list_count)
			list_sel = (uint16_t)(idx - 1u);
	} else if (s == S_ZONES) {
		list_count = codeplug_zone_count();
		list_sel = V->zone_index < list_count ? V->zone_index : 0;
	} else if (s == S_CHANNELS) {
		if (!codeplug_zone(V->zone_index, &zone))
			zone.count = 0;
		list_count = zone.count;
		list_sel = V->zone_pos < list_count ? V->zone_pos : 0;
	}
}

static void open_app(uint8_t a)
{
	switch (a) {
	case APP_SMS: sms_sel = 0; scr = S_SMS; break;
	case APP_SETTINGS: m_col = m_group = m_item = 0; scr = S_MENU; break;
	case APP_CONTACTS: open_list(S_CONTACTS); break;
	case APP_ZONES: open_list(S_ZONES); break;
	case APP_FC: fc_open(); break;
	case APP_PAGER: page_sel = 0; scr = S_PAGER; break;
#if CONFIG_APRS
	case APP_NET: net_open(); break;
#endif
#if CONFIG_PACKET
	case APP_PACKET: pk_open(); break;
#endif
	case APP_CHANNELS: open_list(S_CHANNELS); break;
	default: set_note("NOT IN THIS BUILD"); break;
	}
}


static void entry_start(uint8_t kind)
{
	entry = kind;
	entry_buf[0] = 0;
	entry_private = false;
}

static void entry_done(void)
{
	unsigned long n = strtoul(entry_buf, NULL, 10);
	if (entry_buf[0] == 0) {
		entry = E_NONE;
		return;
	}
	switch (entry) {
	case E_CHANNEL:
		if (n >= 1 && n <= V->zone_size)
			radio_req_zone_pos((uint16_t)(n - 1u));
		else
			set_note("NO SUCH CHANNEL");
		break;
	case E_FREQ: {
		// MHz digits then kHz: 4315750 = 431.5750 MHz, fewer digits padded with zeros
		char d[8] = "0000000";
		memcpy(d, entry_buf, strlen(entry_buf));
		uint32_t hz = (uint32_t)strtoul(d, NULL, 10) * 100u;
		radio_req_vfo_set(hz);
		break;
	}
	case E_TG:
		if (n >= 1 && n <= 16777215ul)
			ui_svc_talk_to((uint32_t)n, entry_private, UI_TALK_TEMPORARY);
		break;
	default: break;
	}
	entry = E_NONE;
}

// F then a digit, or the digit held: what is printed on the K5's key
static void function_key(int d, bool held)
{
	switch (d) {
	case 0: set_mode(is_dmr() ? RADIO_MODE_FM : RADIO_MODE_DMR); break;	// the K5's FM radio: no receiver for it here
	case 1: next_band(); break;
	case 2: pane_switch(); break;
	case 3: vfo_mr(); break;
	case 4: fc_open(); break;
	case 5:
#if CONFIG_APRS
		net_open();
#else
		set_note("NOT IN THIS BUILD");
#endif
		break;
	case 6: radio_req_power(1); break;
	case 7: vox_toggle(); break;
	case 8:
		if (held)
			shift_set((uint8_t)((shift_dir() + 1u) % 3u));
		else
			reverse();
		break;
	case 9: write_start(NULL); break;
	default: break;
	}
}

static void key_main(const input_event_t *ev)
{
	const uint8_t a = ev->action;
	const bool lng = ev->gesture == GESTURE_LONG;
	const int d = digit_of(a);

	// # (F): held = the contacts, twice = the key lock, once = the next key is a function
	if (a == ACT_LOCK || (a == ACT_CONTEXT && !lng && fn && now - fn_at < F_TWICE_MS)) {
		locked = !locked;
		fn = false;
		set_note(locked ? "KEYS LOCKED" : "KEYS UNLOCKED");
		return;
	}
	if (locked) {
		if (a == ACT_CONTEXT && !lng) {
			fn = true;	// the first of the two
			fn_at = now;
		}
		set_note("LOCKED - PRESS # TWICE");
		return;
	}
	if (quad) {	// any key ends the quad scan; it stays on the VFO heard last (the arrow)
		quad_stop();
		return;
	}
	if (a == ACT_CONTEXT && entry == E_TG && !lng) {
		entry_private = !entry_private;
		return;
	}
	if (a == ACT_CONTEXT) {
		entry = E_NONE;
		if (lng) {
			fn = false;
			open_list(S_CONTACTS);
		} else {
			fn = !fn;
			fn_at = now;
		}
		return;
	}
	dw_pause();
	if (a == ACT_QUICK && lng) {
		fn = false;
		quad_start();
		return;
	}
	if (fn) {
		fn = false;
		if (d >= 0)
			function_key(d, false);
		else if (a == ACT_QUICK && is_dmr())
			call_back();
		else if (a == ACT_BACK)
			;	// EXIT after F only cancels F, as on the K5
		else
			key_main(ev);
		return;
	}
	if (d >= 0 && lng && entry == E_NONE) {
		function_key(d, true);
		return;
	}
	if (entry != E_NONE) {
		if (d >= 0) {
			size_t l = strlen(entry_buf);
			size_t max = entry == E_CHANNEL ? 3u : entry == E_FREQ ? 7u : 8u;
			if (l < max) {
				entry_buf[l] = (char)('0' + d);
				entry_buf[l + 1] = 0;
			}
			if (entry == E_CHANNEL && strlen(entry_buf) == 3u)
				entry_done();
			else if (entry == E_FREQ && strlen(entry_buf) == 7u)
				entry_done();
		} else if (a == ACT_SELECT) {
			entry_done();
		} else if (a == ACT_BACK) {
			size_t l = strlen(entry_buf);
			if (l > 0 && !lng)
				entry_buf[l - 1] = 0;
			else
				entry = E_NONE;
		}
		return;
	}
	if (d >= 0) {
		if (is_dmr() && V->vfo)
			entry_start(E_TG);
		else
			entry_start(V->vfo ? E_FREQ : E_CHANNEL);
		entry_buf[0] = (char)('0' + d);
		entry_buf[1] = 0;
		return;
	}
	switch (a) {
	case ACT_NAV_UP:
	case ACT_NAV_DOWN: {
		int8_t dir = a == ACT_NAV_UP ? 1 : -1;
		if (V->vfo)
			radio_req_vfo_step(dir);
		else
			radio_req_channel_step(dir);
		break;
	}
	case ACT_ENC_STEP:
		if (ev->value != 0) {
			if (V->vfo)
				radio_req_vfo_step(ev->value > 0 ? 1 : -1);
			else
				radio_req_channel_step(ev->value > 0 ? 1 : -1);
		}
		break;
	case ACT_NAV_LEFT:
	case ACT_NAV_RIGHT:
		if ((a == ACT_NAV_RIGHT) != (psel == 1u))
			pane_switch();
		break;
	case ACT_SELECT:
		if (lng) {
			m_col = m_group = m_item = 0;	// opens on the first group, as the launcher does
			scr = S_MENU;
		} else {
			app_sel = 0;	// like the K5 menu: always opens on the first entry
			scr = S_LAUNCH;
		}
		break;
	case ACT_BACK:
		radio_req_clear_temporary();
#if CONFIG_DMR
		radio_req_reply_cancel();
#endif
		break;
	case ACT_QUICK:
	case ACT_SCAN: ui_svc_scan(V->scan == 0); break;
	case ACT_USER_1:
	case ACT_VFO_TOGGLE:
		if (V->vfo)
			radio_req_vfo(false);
		else
			vfo_pick(qsel);
		break;
	case ACT_USER_4:
	case ACT_TALK_TARGET:
		if (is_dmr())
			entry_start(E_TG);
		else
			open_list(S_CHANNELS);
		break;
	case ACT_AB:		// SK2: the K5's 1750 Hz key in FM, the timeslot in DMR
		if (is_dmr())
			ui_svc_dmr_timeslot(V->dmr.ts == 1 ? 2 : 1);
		else
			burst();
		break;
	case ACT_USER_2:	// SK2 held: the K5's channel save in FM, hear all in DMR
		if (is_dmr())
			ui_svc_hear_all(!V->dmr.hear_all_latch);
		else
			save_channel();
		break;
	case ACT_USER_3:
	case ACT_POWER: radio_req_power(1); break;
	case ACT_ZONE_UP:
	case ACT_ZONE_DOWN: {
		uint16_t n = codeplug_zone_count();
		if (n > 0)
			radio_req_zone((uint16_t)((V->zone_index + n + (a == ACT_ZONE_UP ? 1u : n - 1u)) % n));
		break;
	}
	case ACT_CALL_BACK: call_back(); break;
	default: break;
	}
}

static void list_nav(const input_event_t *ev)
{
	if (list_count == 0)
		return;
	if (ev->action == ACT_NAV_UP || (ev->action == ACT_ENC_STEP && ev->value < 0))
		list_sel = list_sel == 0 ? (uint16_t)(list_count - 1u) : (uint16_t)(list_sel - 1u);
	else if (ev->action == ACT_NAV_DOWN || (ev->action == ACT_ENC_STEP && ev->value > 0))
		list_sel = (uint16_t)((list_sel + 1u) % list_count);
}

static void key_menu(const input_event_t *ev)
{
	const group_t *g = &GROUPS[m_group];
	const uint8_t a = ev->action;
	int dir = a == ACT_NAV_UP ? -1 : a == ACT_NAV_DOWN ? 1 : a == ACT_ENC_STEP ? (ev->value > 0 ? 1 : -1) : 0;
	switch (m_col) {
	case 0:
		if (dir)
			m_group = (uint8_t)((m_group + GROUP_COUNT + (unsigned)(dir + (int)GROUP_COUNT)) % GROUP_COUNT);
		else if (a == ACT_SELECT || a == ACT_NAV_RIGHT) {
			m_col = 1;
			m_item = 0;
		} else if (a == ACT_BACK)
			scr = S_MAIN;
		break;
	case 1:
		if (dir)
			m_item = (uint8_t)((m_item + g->count + (unsigned)(dir + (int)g->count)) % g->count);
		else if ((a == ACT_SELECT || a == ACT_NAV_RIGHT) && !item_fixed(g->items[m_item]))
			m_col = 2;
		else if (a == ACT_BACK || a == ACT_NAV_LEFT)
			m_col = 0;
		break;
	default:
		// UP = the next value, as on the K5
#if CONFIG_APRS_RX
		if ((g->items[m_item] == I_RIC1 || g->items[m_item] == I_RIC2) && (digit_of(a) >= 0 || a == ACT_QUICK)) {
			const bool second = g->items[m_item] == I_RIC2;
			uint32_t r = a == ACT_QUICK ? 0u : ric_get(second) * 10u + (uint32_t)digit_of(a);
			ric_set(second, r <= PAGER_RIC_MAX ? r : (uint32_t)digit_of(a));
			break;
		}
#endif
		if (dir) {
			confirm_del = confirm_reset = false;
			item_change(g->items[m_item], -dir);
		} else if (a == ACT_SELECT) {
			item_act(g->items[m_item]);
			if (!confirm_del && !confirm_reset)	// a second MENU confirms
				m_col = 1;
		} else if (a == ACT_BACK || a == ACT_NAV_LEFT) {
			confirm_del = confirm_reset = false;
			m_col = 1;
		}
		break;
	}
}

static void key_write(const input_event_t *ev)
{
	const uint8_t a = ev->action;
	const int d = digit_of(a);
	textin_t *ti = w_field == 0 ? &ti_to : &ti_text;
	if (d >= 0) {
		ti_digit(ti, (uint8_t)d);
		return;
	}
	switch (a) {
	case ACT_CONTEXT: ti->mode = (uint8_t)((ti->mode + 1u) % 3u); ti->key = -1; break;
	case ACT_QUICK:
		if (ev->gesture == GESTURE_LONG)
			ti->buf[0] = 0;
		else
			ti_back(ti);
		break;
	case ACT_NAV_UP:
	case ACT_NAV_DOWN: w_field ^= 1u; break;
	case ACT_SELECT:
		if (w_field == 0)
			w_field = 1;
		else
			write_send();
		break;
	case ACT_BACK:
		if (w_field == 1 && w_text[0])
			ti_back(ti);
		else
			scr = S_SMS;
		break;
	default: break;
	}
}

static void key_lists(const input_event_t *ev)
{
	const uint8_t a = ev->action;
	if (a == ACT_BACK) {
		scr = scr == S_LIST ? S_SMS : S_MAIN;
		return;
	}
	list_nav(ev);
	if (a != ACT_SELECT || list_count == 0) {
		if (scr == S_LIST && a == ACT_QUICK)
			write_start(NULL);
		return;
	}
	switch (scr) {
	case S_LIST:
		reading = list_sel;
		confirm = false;
		if (load_message())
			scr = S_READ;
		break;
	case S_CONTACTS:
		talk_to_contact((uint16_t)(list_sel + 1u));
		scr = S_MAIN;
		break;
	case S_ZONES:
		radio_req_zone(list_sel);
		scr = S_MAIN;
		break;
	case S_CHANNELS:
		radio_req_zone_pos(list_sel);
		scr = S_MAIN;
		break;
	default: break;
	}
}

static void key_read(const input_event_t *ev)
{
	switch (ev->action) {
	case ACT_BACK: scr = S_LIST; break;
	case ACT_SELECT: write_start(read_from); break;
	case ACT_QUICK:
		if (!confirm) {
			confirm = true;
			break;
		}
		confirm = false;
		if (folder == 0)
			ui_svc_msg_delete(reading);
#if CONFIG_APRS
		else
			ui_svc_aprs_msg_delete((uint8_t)reading);
#endif
		scr = S_LIST;
		break;
	case ACT_NAV_UP:
	case ACT_NAV_DOWN: {
		uint16_t n = folder_count(folder);
		if (n == 0)
			break;
		reading = (uint16_t)((reading + n + (ev->action == ACT_NAV_DOWN ? 1u : n - 1u)) % n);
		confirm = false;
		load_message();
		break;
	}
	default: break;
	}
}

void ui_app_key(const input_event_t *ev)
{
	if (ev->action == ACT_PTT || ev->action == ACT_MONITOR || ev->gesture == GESTURE_UP)
		return;	// the radio core has those
	if (ev->gesture == GESTURE_DOWN && ev->action != ACT_ENC_STEP)
		return;
	dirty = true;
	if (pop_until != 0) {	// any key closes the popup; MENU on a message opens it
		pop_until = 0;
		if (ev->action != ACT_SELECT || pop_title[0] != 'S')
			return;
		folder = pop_text[0] == 'K' ? 1 : 0;
		list_sel = 0;
		scr = S_LIST;
		return;
	}
	switch (scr) {
	case S_MAIN: key_main(ev); break;
	case S_LAUNCH: {
		int d = digit_of(ev->action);
		if (d >= 1 && d <= APPS)
			open_app((uint8_t)(d - 1));
		else if (ev->action == ACT_NAV_UP || (ev->action == ACT_ENC_STEP && ev->value < 0))
			app_sel = (uint8_t)((app_sel + APPS - 1u) % APPS);
		else if (ev->action == ACT_NAV_DOWN || (ev->action == ACT_ENC_STEP && ev->value > 0))
			app_sel = (uint8_t)((app_sel + 1u) % APPS);
		else if (ev->action == ACT_SELECT)
			open_app(app_sel);
		else if (ev->action == ACT_BACK)
			scr = S_MAIN;
		break;
	}
	case S_MENU: key_menu(ev); break;
	case S_SMS:
		if (ev->action == ACT_NAV_UP)
			sms_sel = (uint8_t)((sms_sel + 2u) % 3u);
		else if (ev->action == ACT_NAV_DOWN)
			sms_sel = (uint8_t)((sms_sel + 1u) % 3u);
		else if (ev->action == ACT_BACK)
			scr = S_MAIN;
		else if (ev->action == ACT_SELECT) {
			if (sms_sel == 0) {
				write_start(NULL);
			} else {
				folder = (uint8_t)(sms_sel - 1u);
				list_sel = 0;
				scr = S_LIST;
			}
		}
		break;
	case S_READ: key_read(ev); break;
	case S_WRITE: key_write(ev); break;
	case S_FC: key_fc(ev); break;
	case S_PAGER: key_pager(ev); break;
#if CONFIG_PACKET
	case S_PKT: key_pkt(ev); break;
#endif
#if CONFIG_APRS
	case S_NET: key_net(ev); break;
#endif
	default: key_lists(ev); break;
	}
}

bool ui_app_key_while_dark(const input_event_t *ev)
{
	return ev->action == ACT_ENC_STEP;	// the knob still changes the channel in the dark
}

// --- events from the packages behind ---

#define UI_EVENTS	8
static ui_event_t events[UI_EVENTS];
static volatile uint8_t ev_head, ev_tail;

bool ui_notify(const ui_event_t *ev)
{
	bool ok = false;
	ui_crit_enter();
	uint8_t next = (uint8_t)((ev_head + 1u) % UI_EVENTS);
	if (next != ev_tail) {
		events[ev_head] = *ev;
		ev_head = next;
		ok = true;
	}
	ui_crit_exit();
	return ok;
}

static void who(char *out, size_t n, const ui_event_t *ev)
{
	if (ev->name[0])
		snprintf(out, n, "%s", ev->name);
	else
		snprintf(out, n, "%lu", (unsigned long)ev->id);
}

static void handle_event(const ui_event_t *ev)
{
	char w[20], b[72];
	who(w, sizeof w, ev);
	switch (ev->kind) {
	case UI_EV_MESSAGE:
		snprintf(b, sizeof b, "DMR %s: %s", w, ev->text);
		popup("SMS - MENU = READ", b);
		ui_svc_beep(UI_BEEP_MESSAGE);
		break;
	case UI_EV_APRS_MESSAGE:
		visit_answer(w);
#if CONFIG_APRS
		if (net_quiet(w)) {
			dirty = true;
			break;	// a part of the Internet answer: the app shows it
		}
#endif
		snprintf(b, sizeof b, "K5 %s: %s", w, ev->text);
		popup("SMS - MENU = READ", b);
		ui_svc_beep(UI_BEEP_MESSAGE);
		break;
	case UI_EV_MESSAGE_SENT:
		set_note(ev->ok ? (ev->index == 1 ? "SMS SENT" : "SMS DELIVERED") : "SMS NOT DELIVERED");
		break;
	case UI_EV_CALL_ALERT:
		popup("CALL ALERT", w);
		ui_svc_beep(UI_BEEP_CALL_ALERT);
		break;
	case UI_EV_PRIVATE_CALL:
		popup("PRIVATE CALL", w);
		break;
	case UI_EV_EMERGENCY:
		popup("EMERGENCY", w);
		ui_svc_beep(UI_BEEP_CALL_ALERT);
		break;
	case UI_EV_SCAN_STOPPED: set_note("SCAN STOPPED"); break;
	case UI_EV_HOTSPOT_STARTED: set_note("HOTSPOT MODE"); break;
	case UI_EV_POWER_OFF_FAILED: power_off_due = false; break;
	default: break;
	}
}

bool ui_app_tick(const radio_view_t *v, uint32_t now_ms)
{
	static uint32_t serial_seen;
	V = v;
	now = now_ms;
	ui_svc_poll();
	ui_svc_keys_poll();
	while (ev_tail != ev_head) {
		ui_event_t ev = events[ev_tail];
		ev_tail = (uint8_t)((ev_tail + 1u) % UI_EVENTS);
		handle_event(&ev);
	}
	if (note[0] && (int32_t)(now - note_until) >= 0) {
		note[0] = 0;
		dirty = true;
	}
	if (pop_until != 0 && (int32_t)(now - pop_until) >= 0) {
		pop_until = 0;
		dirty = true;
	}
	if (fn || entry != E_NONE || scr == S_WRITE || scr == S_PKT || scr == S_NET)
		dirty = true;	// the cursor blinks
	vfo_follow();
	pane_tick();
	if (fn && now - fn_at >= 5000u) {	// F waits 5 s for its key, as on the K5
		fn = false;
		dirty = true;
	}
	// the automatic key lock (Settings > System > Key lock): on the main screen, the keys left alone that long
	int32_t lock_s = ui_svc_setting_get(UI_SET_AUTO_LOCK_S);
	if (lock_s > 0 && !locked && scr == S_MAIN && v->state == RS_IDLE && input_idle_ms() >= (uint32_t)lock_s * 1000u) {
		locked = true;
		dirty = true;
	}
	quad_tick();
	fc_tick();
	visit_tick();
#if CONFIG_PACKET
	pk_tick();
#endif
#if CONFIG_APRS
	net_tick();
#endif
	pager_poll();
	// auto power off: no key for the time set and the radio quiet
	int32_t off_min = ui_svc_setting_get(UI_SET_AUTO_OFF_MIN);
	if (off_min > 0 && !power_off_due && input_idle_ms() >= (uint32_t)off_min * 60000u && v->state == RS_IDLE)
		power_off_due = true;
	else if (input_idle_ms() < 1000u)
		power_off_due = false;
	// the main screen follows the radio: redraw on any change of the view, at most at the task's frame rate
	uint32_t s = radio_view_serial();
	if (s != serial_seen) {
		serial_seen = s;
		dirty = true;
	}
	bool d = dirty;
	dirty = false;
	return d;
}

void ui_app_draw(void)
{
	W = gfx_width();
	H = gfx_height();
	gfx_clear(GLASS);
	switch (scr) {
	case S_MAIN: draw_main(); break;
	case S_LAUNCH: draw_launcher(); break;
	case S_MENU: draw_menu(); break;
	case S_SMS: draw_sms(); break;
	case S_LIST: draw_list(); break;
	case S_READ: draw_read(); break;
	case S_WRITE: draw_write(); break;
	case S_CONTACTS: draw_codeplug_list("CONTACTS", contact_row); break;
	case S_ZONES: draw_codeplug_list("ZONES", zone_row); break;
	case S_CHANNELS: draw_codeplug_list(zone.name[0] ? zone.name : "CHANNELS", channel_row); break;
	case S_FC: draw_fc(); break;
	case S_PAGER: draw_pager(); break;
#if CONFIG_PACKET
	case S_PKT: draw_pkt(); break;
#endif
#if CONFIG_APRS
	case S_NET: draw_net(); break;
#endif
	default: break;
	}
	if (pop_until != 0)
		draw_popup();
	draws++;
}

void ui_app_init(void)
{
	V = &view_none;
	scr = S_MAIN;
	ev_head = ev_tail = 0;
	entry = E_NONE;
	fn = locked = power_off_due = wake_req = false;
	pop_until = 0;
	note[0] = 0;
	for (uint8_t id = 0; id < UI_SET_COUNT; id++)
		ui_svc_apply(id, ui_svc_setting_get(id));
	qv_load();
	pane_init();
	quad = false;
	visit_pos = -1;
#if CONFIG_PACKET
	pk_call[0] = pk_via[0] = pk_line[0] = pk_log[0][0] = 0;
	pk_head = pk_scroll = pk_field = 0;
	pk_n = 1;
	pk_pos = -1;
	pk_gave_up = pk_ask_disc = false;
#endif
#if CONFIG_APRS
	net_mode = NM_GROUPS;
	net_to[0] = net_in[0] = net_ans[0] = 0;
#endif
#if CONFIG_APRS_RX
	pager_apply();
#endif
	int32_t b = ui_svc_setting_get(UI_SET_BRIGHTNESS);
	brightness = (uint8_t)(b >= 10 && b <= 100 ? b : 100);
	dirty = true;
}

uint8_t ui_app_brightness(void) { return brightness; }
int16_t ui_app_backlight_hold(void) { return -1; }
bool ui_app_take_backlight_reapply(void) { return false; }

bool ui_app_take_wake(void)
{
	bool w = wake_req;
	wake_req = false;
	return w;
}

bool ui_app_power_off_due(void) { return power_off_due; }

void ui_dirty(void) { dirty = true; }

void ui_app_status(ui_app_status_t *st)
{
	memset(st, 0, sizeof *st);
	st->screen = SCREEN_NAMES[scr];
	st->depth = scr == S_MAIN ? 0 : scr == S_LAUNCH || scr == S_MENU ? 1 : 2;
	st->focus = scr == S_MENU ? m_item : list_sel;
	st->count = list_count;
	st->locked = locked;
	st->unlock_key = "context";
	st->banner = pop_until != 0 ? pop_title : "";
	st->toast = note;
	st->query = entry_buf;
	st->draws = draws;
	st->volbar = -1;
}

const char *ui_app_focus_label(void) { return ""; }

void ui_layout_init(void) { }

// The K5 boot screen: the call (or the radio's name) big in a frame, the version under it
void ui_draw_splash(const char *board_name, const char *version, const char *line1, const char *line2)
{
	char t[40];
	W = gfx_width();
	H = gfx_height();
	gfx_clear(GLASS);
	frame(0, 0, W, H);
	frame(2, 2, W - 4, H - 4);
	if (settings_read_field(ST_OFF(mallu_flags), 1u) & SETTINGS_MALLU_NO_BOOT)
		line1 = line2 = NULL;	// Settings > Display > Boot text off
	const char *big = line1 != NULL && line1[0] ? line1 : "MALLU";
	centered(width(HUGE, big) <= W - 8 ? HUGE : BIG, 0, W, 26, big, false);
	snprintf(t, sizeof t, "MALLU %s", version);
	centered(SMALL, 0, W, 60, t, false);
	centered(TINY, 0, W, 76, board_name, false);
	if (line2 != NULL && line2[0])
		centered(TINY, 0, W, 88, line2, false);
	centered(TINY, 0, W, H - 16, "DF5LC  OK8LC", false);
}

#endif
