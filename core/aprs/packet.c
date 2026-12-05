// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// Packet radio on the channel in use (packet.h)
#include <string.h>
#include "config.h"
#include "aprs/packet.h"

#if CONFIG_PACKET

#include "aprs/aprs_int.h"
#include "aprs/ax25link.h"

static struct {
	ax25l_t link;
	uint8_t pool[PACKET_POOL];	// frames for the air: a 16-bit length, then the frame
	uint16_t used;
	uint8_t n;
	char rx[PACKET_RX_RING];
	uint16_t rx_head, rx_len;
	bool channel_ok, terminal;
	uint8_t event;
	uint16_t events;
	uint32_t rx_frames, tx_frames;
	uint32_t last_ms, now;
	bool host;
} p;

static void queue(const uint8_t *frame, size_t n)
{
	if (p.n >= PACKET_FRAMES || p.used + 2u + n > PACKET_POOL)
		return;		// the link sends it again; a host program does too
	p.pool[p.used] = (uint8_t)(n & 0xFFu);
	p.pool[p.used + 1u] = (uint8_t)(n >> 8);
	memcpy(&p.pool[p.used + 2u], frame, n);
	p.used = (uint16_t)(p.used + 2u + n);
	p.n++;
	p.last_ms = p.now;
	aprs_changed();
}

static void link_out(const uint8_t *frame, size_t n, void *ctx)
{
	(void)ctx;
	p.host = false;
	queue(frame, n);
}

static void link_data(const uint8_t *d, size_t n, void *ctx)
{
	(void)ctx;
	for (size_t i = 0; i < n; i++) {
		char c = (char)d[i];
		if (c == '\r')
			c = '\n';
		if (p.rx_len == PACKET_RX_RING) {	// the oldest goes
			p.rx_head = (uint16_t)((p.rx_head + 1u) % PACKET_RX_RING);
			p.rx_len--;
		}
		p.rx[(p.rx_head + p.rx_len) % PACKET_RX_RING] = c;
		p.rx_len++;
	}
	aprs_changed();
}

static void link_event(ax25l_event_t ev, void *ctx)
{
	(void)ctx;
	p.event = (uint8_t)ev;
	p.events++;
	p.last_ms = p.now;
	aprs_changed();
}

void packet_init(void)
{
	memset(&p, 0, sizeof(p));
	const ax25l_io_t io = { link_out, link_data, link_event, NULL };
	ax25l_init(&p.link, NULL, &io);
}

void packet_tick(const ax25_addr_t *me, bool me_ok, uint32_t now_ms)
{
	p.now = now_ms;
	if (me_ok) {
		ax25_addr_t m = *me;
		m.ssid = 0;	// the station's own call, as K5 SMS uses it
		m.h = false;
		ax25l_set_me(&p.link, &m);
	}
	ax25l_tick(&p.link, now_ms);
}

bool packet_rx_frame(const ax25_frame_t *f, uint32_t now_ms)
{
	p.now = now_ms;
	if (f->control == AX25_CONTROL_UI && f->pid == AX25_PID_NONE)
		return false;	// APRS
	// A station connecting to us is taken only with the terminal open: else the host's program may be the one
	if (p.link.state == AX25L_FREE && !p.terminal)
		return true;
	if (ax25l_rx(&p.link, f, now_ms)) {
		p.rx_frames++;
		p.last_ms = now_ms;
	}
	return true;
}

bool packet_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	p.now = now_ms;
	uint8_t before = p.n;
	queue(frame, n);
	if (p.n == before)
		return false;
	p.host = true;
	return true;
}

bool packet_listen(void)
{
	return p.terminal || p.link.state != AX25L_FREE || p.n != 0 ||
	       (p.last_ms != 0 && (int32_t)(p.now - p.last_ms) < (int32_t)PACKET_HOLD_MS);
}

bool packet_rf_ready(void) { return p.n != 0 && p.channel_ok; }

uint8_t packet_rf_count(void) { return p.n; }

const uint8_t *packet_rf_frame(uint8_t i, uint16_t *len)
{
	size_t at = 0;
	for (uint8_t k = 0; k < i && k < p.n; k++)
		at += 2u + (size_t)(p.pool[at] | p.pool[at + 1u] << 8);
	*len = (uint16_t)(p.pool[at] | p.pool[at + 1u] << 8);
	return &p.pool[at + 2u];
}

void packet_rf_drop(uint8_t n)
{
	if (n > p.n)
		n = p.n;
	size_t at = 0;
	for (uint8_t k = 0; k < n; k++)
		at += 2u + (size_t)(p.pool[at] | p.pool[at + 1u] << 8);
	memmove(p.pool, &p.pool[at], p.used - at);
	p.used = (uint16_t)(p.used - at);
	p.n = (uint8_t)(p.n - n);
	p.tx_frames += n;
	aprs_changed();
}

// --- the front end's side ---

static bool parse_via(const char *via, ax25_addr_t *d, uint8_t *nd)
{
	*nd = 0;
	while (via != NULL && *via != '\0') {
		while (*via == ' ' || *via == ',')
			via++;
		if (*via == '\0')
			break;
		const char *e = via;
		while (*e != '\0' && *e != ',' && *e != ' ')
			e++;
		if (*nd >= AX25L_MAX_DIGIS || !ax25_addr_parse(via, (size_t)(e - via), &d[*nd]))
			return false;
		d[*nd].h = false;
		(*nd)++;
		via = e;
	}
	return true;
}

bool packet_connect(const char *call, const char *via, uint32_t now_ms)
{
	ax25_addr_t to, d[AX25L_MAX_DIGIS];
	uint8_t nd;
	if (call == NULL || !ax25_addr_parse(call, strlen(call), &to) || !parse_via(via, d, &nd))
		return false;
	to.h = false;
	LOCK();
	p.now = now_ms;
	p.last_ms = now_ms;
	bool ok = ax25l_connect(&p.link, &to, d, nd, now_ms);
	aprs_changed();
	UNLOCK();
	return ok;
}

void packet_disconnect(uint32_t now_ms)
{
	LOCK();
	p.now = now_ms;
	ax25l_disconnect(&p.link, now_ms);
	aprs_changed();
	UNLOCK();
}

bool packet_send_line(const char *text, uint32_t now_ms)
{
	size_t n = strlen(text);
	LOCK();
	p.now = now_ms;
	bool ok = p.link.state == AX25L_CONNECTED && AX25L_TXBUF - p.link.tx_len >= n + 1u;
	if (ok) {
		const uint8_t cr = '\r';
		ax25l_write(&p.link, (const uint8_t *)text, n, now_ms);
		ax25l_write(&p.link, &cr, 1, now_ms);
		p.last_ms = now_ms;
	}
	UNLOCK();
	return ok;
}

size_t packet_read(char *out, size_t max)
{
	LOCK();
	size_t n = 0;
	while (n < max && p.rx_len != 0) {
		out[n++] = p.rx[p.rx_head];
		p.rx_head = (uint16_t)((p.rx_head + 1u) % PACKET_RX_RING);
		p.rx_len--;
	}
	UNLOCK();
	return n;
}

void packet_view(packet_view_t *v)
{
	LOCK();
	memset(v, 0, sizeof(*v));
	v->state = p.link.state;
	if (p.link.state != AX25L_FREE)
		ax25_addr_format(&p.link.peer, false, v->peer);
	v->unacked = (uint16_t)ax25l_pending(&p.link);
	v->queued = p.n;
	v->event = p.event;
	v->events = p.events;
	v->rx_frames = p.rx_frames;
	v->tx_frames = p.tx_frames;
	v->wants_air = packet_listen();
	v->last_ms = p.last_ms;
	v->host = p.host;
	UNLOCK();
}

void packet_set_channel(bool ok, bool terminal)
{
	LOCK();
	p.channel_ok = ok;
	p.terminal = terminal;
	UNLOCK();
}

#endif
