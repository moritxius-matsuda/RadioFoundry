// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// The mallu front end (CONFIG_UI_MALLU): the screens of the mallu firmware on the UV-K5, laid out for a 160 px color
// panel, with the DMR functions added. It replaces RadioFoundry's own front end (ui_app.c and the screens it drives)
// and keeps everything behind it: the radio core, the codeplug, the settings store, messages and APRS. Only the
// entry points of ui_app.h, ui_notify and the splash are implemented here; ui.c runs them as before.
//
// Keys (UV-K5 name: DM-1701 key): MENU = green, EXIT = red, UP / DOWN = arrows and the channel knob, * = star,
// F = #, the digits. Side keys: SK2 short = DMR timeslot / FM bandwidth, SK2 long = hear all, SK3 = TX power,
// P1 (left) = VFO / channel, P2 (right) = talk group entry.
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
	S_PAGER } screen_t;
static const char *const SCREEN_NAMES[] = { "home", "launcher", "settings", "sms", "inbox", "message", "write",
	"contacts", "zones", "channels", "freq-search", "pager" };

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

static void draw_main(void)
{
	char t[48], f[16], line[64];
	const channel_t *c = &V->ch;
	const bool tx = V->state == RS_TX;
	const bool rx = V->state == RS_RX || (is_dmr() && V->dmr.state == RDMR_RX);

	// line 0: where we are, the mode, RX / TX
	if (V->vfo)
		snprintf(t, sizeof t, "VFO %c", 'A' + qsel);
	else
		snprintf(t, sizeof t, "CH%03u", (unsigned)(V->zone_pos + 1u));
	int x = text(TINY, 1, 1, t, true) + 3;
	x = text(TINY, x, 1, mode_name(c->mode), false) + 3;
	if (is_dmr()) {
		snprintf(t, sizeof t, "TS%u CC%u", (unsigned)V->dmr.ts, (unsigned)V->dmr.cc);
		text(TINY, x, 1, t, false);
	} else if (!V->vfo) {
		char z[12];
		gfx_text_fit(TINY, V->zone_name, 60, z, sizeof z);
		text(TINY, x, 1, z, false);
	}
	if (tx || rx)
		right(TINY, 1, tx ? " TX " : " RX ", true);
	else if (quad)
		right(TINY, 1, " QUAD ", true);
	else if (V->scan)
		right(TINY, 1, " SCAN ", true);

	if (quad) {
		draw_quad();
	} else {
		// big line: what is typed, else the name, else the frequency
		fmt_freq(f, sizeof f, c->rx_hz);
		const char *big = c->name[0] != 0 && !V->vfo ? c->name : f;
		if (entry != E_NONE) {
			static const char *const PRE[] = { "", "CH ", "", "TG " };
			snprintf(t, sizeof t, "%s%s_", entry == E_TG && entry_private ? "PC " : PRE[entry], entry_buf);
			big = t;
		}
		centered(width(HUGE, big) <= W - 4 ? HUGE : BIG, 0, W, 10, big, false);

		// frequency and shift
		if (big != f) {
			snprintf(line, sizeof line, "%s", f);
		} else {
			line[0] = 0;
		}
		if (c->tx_hz != c->rx_hz && c->tx_hz != 0) {
			uint32_t d = c->tx_hz > c->rx_hz ? c->tx_hz - c->rx_hz : c->rx_hz - c->tx_hz;
			size_t l = strlen(line);
			snprintf(line + l, sizeof line - l, "%s%c%lu.%03lu", l ? " " : "", c->tx_hz > c->rx_hz ? '+' : '-',
				 (unsigned long)(d / 1000000u), (unsigned long)(d % 1000000u / 1000u));
		} else if (line[0] == 0) {
			snprintf(line, sizeof line, "SIMPLEX");
		}
		text(SMALL, 2, 35, line, false);

		// TX power, bandwidth / the talk group
		if (is_dmr()) {
			char name[20];
			if (V->dmr.target_name[0])
				gfx_text_fit(SMALL, V->dmr.target_name, W - 60, name, sizeof name);
			else
				name[0] = 0;
			snprintf(line, sizeof line, "%s %lu %s", V->dmr.target_private ? "PC" : "TG", (unsigned long)V->dmr.target_id,
				 name);
			if (V->dmr.hear_all)
				text(TINY, W - 11, 50, "*", true);
		} else if (c->rx_only) {
			snprintf(line, sizeof line, "RX ONLY %s", c->bw == RADIO_BW_25K ? "25K" : "12.5K");
		} else {
			snprintf(line, sizeof line, "TX %s %s", board_power_name(V->power, c->tx_hz), c->bw == RADIO_BW_25K ? "25K" : "12.5K");
		}
		text(SMALL, 2, 48, line, false);

		// DMR: who talks now, or who talked last
		if (is_dmr()) {
			const radio_dmr_call_t *k = NULL;
			const char *pre = "";
			if (V->dmr.state == RDMR_RX || V->dmr.state == RDMR_RX_OTHER) {
				k = &V->dmr.call;
				pre = "<";
			} else if (V->dmr.last_ms != 0) {
				k = &V->dmr.last;
				pre = "L";
			}
			if (k != NULL) {
				const char *nm = V->dmr.alias[0] && k == &V->dmr.call ? V->dmr.alias : k->src_name;
				snprintf(line, sizeof line, "%s %lu %s", pre, (unsigned long)k->src, nm);
				char fit[30];
				gfx_text_fit(SMALL, line, W - 4, fit, sizeof fit);
				text(SMALL, 2, 61, fit, k == &V->dmr.call);
			}
		} else {
			char rt[10], tt[10];
			fmt_tone(rt, sizeof rt, &c->rx_tone);
			fmt_tone(tt, sizeof tt, &c->tx_tone);
			snprintf(line, sizeof line, "RX %s  TX %s", rt, tt);
			if (c->rx_tone.type != TONE_NONE || c->tx_tone.type != TONE_NONE)
				text(SMALL, 2, 61, line, false);
		}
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
	snprintf(t, sizeof t, "%u.%02uV", (unsigned)(V->battery_mv / 1000u), (unsigned)(V->battery_mv % 1000u / 10u));
	right(SMALL, 92, t, false);
	x = W - width(SMALL, t) - 5;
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
	else if (V->scan)
		bottom = "SCAN   * = STOP";
	if (bottom != NULL) {
		text(TINY, 1, 108, bottom, fn && !note[0]);
	} else {
		if (V->squelch)
			snprintf(line, sizeof line, "SQ %u", (unsigned)V->squelch);
		else
			snprintf(line, sizeof line, "SQ OPEN");
		size_t l = strlen(line);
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

typedef enum { APP_SMS, APP_SETTINGS, APP_CONTACTS, APP_ZONES, APP_CHANNELS, APP_FC, APP_PAGER, APPS } app_t;
static const char *const APP_NAMES[APPS] = { "SMS", "SETTINGS", "CONTACTS", "ZONES", "CHANNELS", "FREQ", "PAGER" };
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
	footer("UP/DOWN  MENU = OPEN  1-7");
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

#define ST_OFF(f)	offsetof(settings_t, f)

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

// the channel in this zone named "<kind>" or "<kind> <call>" (call NULL: any), its position or -1
static int find_kind(const char *kind, const char *call)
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
		if (call == NULL || same_ci(rest, call, strlen(call) + 1u))
			return (int)i;
	}
	return -1;
}

static bool visit_send(const char *to, const char *msg, bool via)
{
	const int pos = via ? find_kind("PKT", NULL) : find_kind("GW", to);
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
};

typedef struct {
	const char *name;
	uint8_t count;
	uint8_t items[9];
} group_t;

static const group_t GROUPS[] = {
	{ "Radio", 9, { I_MODE, I_POWER, I_SQL, I_BW, I_STEP, I_TOT, I_MIC, I_RXTONE, I_TXTONE } },
	{ "DMR", 8, { I_CC, I_TS, I_HEARALL, I_MYID, I_PROFILE, I_MSGFMT, I_PERMIT, I_REPLY } },
#if CONFIG_APRS
	{ "SMS", 8, { I_K5RX, I_K5MODE, I_K5SPEED, I_K5DIGI, I_K5OTHERS, I_VIA, I_FSKINV, I_FSKORDER } },
	{ "APRS", 4, { I_BEACON, I_APRSRX, I_SSID, I_SENDNOW } },
#endif
#if CONFIG_APRS_RX
	{ "Pager", 3, { I_PAGER, I_RIC1, I_RIC2 } },
#endif
	{ "Display", 2, { I_BRIGHT, I_LIGHT } },
	{ "Sound", 2, { I_BEEP, I_BEEPVOL } },
	{ "Power", 2, { I_SAVER, I_AUTOOFF } },
	{ "About", 2, { I_VERSION, I_BATTERY } },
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
	default: break;
	}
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
	default: break;
	}
}

// read-only rows: no column 2
static bool item_fixed(uint8_t it) { return it == I_MYID || it == I_VERSION || it == I_BATTERY; }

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
	const int c0 = 0, w0 = 40, c1 = 42, w1 = 56, c2 = 100, w2 = W - 100;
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
	default: open_list(S_CHANNELS); break;
	}
}

static int digit_of(uint8_t act) { return act >= ACT_DIGIT_0 && act <= ACT_DIGIT_9 ? act - ACT_DIGIT_0 : -1; }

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

static void function_key(int d)
{
	switch (d) {
	case 0: set_mode(is_dmr() ? RADIO_MODE_FM : RADIO_MODE_DMR); break;
	case 1: radio_req_power(1); break;
	case 2: radio_req_bandwidth(V->ch.bw == RADIO_BW_25K ? RADIO_BW_12K5 : RADIO_BW_25K); break;
	case 3: vfo_pick(V->vfo ? (uint8_t)(qsel + 1u) : qsel); break;	// VFO, then A > B > C > D
	case 4: radio_req_squelch(1); break;
	case 5: ui_svc_scan(V->scan == 0); break;
	case 6: if (is_dmr()) ui_svc_dmr_timeslot(V->dmr.ts == 1 ? 2 : 1); break;
	case 7: if (is_dmr()) ui_svc_hear_all(!V->dmr.hear_all_latch); break;
	case 8: if (is_dmr()) entry_start(E_TG); break;
	case 9: if (is_dmr()) call_back(); break;
	default: break;
	}
}

static void key_main(const input_event_t *ev)
{
	const uint8_t a = ev->action;
	const bool lng = ev->gesture == GESTURE_LONG;
	const int d = digit_of(a);

	if (a == ACT_LOCK || (a == ACT_CONTEXT && lng)) {
		locked = !locked;
		fn = false;
		set_note(locked ? "KEYS LOCKED" : "KEYS UNLOCKED");
		return;
	}
	if (locked) {
		set_note("LOCKED: HOLD #");
		return;
	}
	if (quad) {	// any key ends the quad scan; it stays on the VFO heard last (the arrow)
		quad_stop();
		return;
	}
	if (a == ACT_QUICK && lng) {
		quad_start();
		return;
	}
	if (fn) {
		fn = false;
		if (d >= 0)
			function_key(d);
		else if (a == ACT_QUICK)
			ui_svc_talk_to(0, false, UI_TALK_DEFAULT);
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
		} else if (a == ACT_CONTEXT && entry == E_TG) {
			entry_private = !entry_private;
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
	case ACT_CONTEXT: fn = true; break;			// F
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
	case ACT_AB:
		if (is_dmr())
			ui_svc_dmr_timeslot(V->dmr.ts == 1 ? 2 : 1);
		else
			radio_req_bandwidth(V->ch.bw == RADIO_BW_25K ? RADIO_BW_12K5 : RADIO_BW_25K);
		break;
	case ACT_USER_2: if (is_dmr()) ui_svc_hear_all(!V->dmr.hear_all_latch); break;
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
		if (dir)
			item_change(g->items[m_item], -dir);
		else if (a == ACT_SELECT) {
			item_act(g->items[m_item]);
			m_col = 1;
		} else if (a == ACT_BACK || a == ACT_NAV_LEFT)
			m_col = 1;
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
	if (fn || entry != E_NONE || scr == S_WRITE)
		dirty = true;	// the cursor blinks
	vfo_follow();
	quad_tick();
	fc_tick();
	visit_tick();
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
	quad = false;
	visit_pos = -1;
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
