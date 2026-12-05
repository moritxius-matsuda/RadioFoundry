// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
//
// One AX.25 2.0 connection (ax25link.h)
#include <string.h>
#include "config.h"
#include "aprs/ax25link.h"

#if CONFIG_PACKET

// Control fields (P / F bit 0x10 apart)
#define C_SABM		0x2Fu
#define C_DISC		0x43u
#define C_UA		0x63u
#define C_DM		0x0Fu
#define C_FRMR		0x87u
#define C_RR		0x01u
#define C_RNR		0x05u
#define C_REJ		0x09u
#define PF		0x10u

static void send(ax25l_t *l, uint8_t control, bool command, const uint8_t *info, size_t n)
{
	ax25_frame_t f;
	memset(&f, 0, sizeof(f));
	f.dst = l->peer;
	f.src = l->me;
	f.dst.h = command;	// AX.25 2.0 6.1.2: command C bits 1 0, response 0 1
	f.src.h = !command;
	for (uint8_t i = 0; i < l->ndigi; i++) {
		f.digi[i] = l->digi[i];
		f.digi[i].h = false;
	}
	f.ndigi = l->ndigi;
	f.control = control;
	f.pid = AX25_PID_NONE;
	f.info = info;
	f.info_len = (uint16_t)n;
	uint8_t buf[AX25L_FRAME_MAX];
	size_t k = ax25_encode(&f, buf, sizeof(buf));
	if (k != 0 && l->io.out != NULL)
		l->io.out(buf, k, l->io.ctx);
}

static void event(ax25l_t *l, ax25l_event_t ev)
{
	if (l->io.event != NULL)
		l->io.event(ev, l->io.ctx);
}

static uint32_t t1_ms(const ax25l_t *l) { return AX25L_T1_MS + AX25L_T1_DIGI_MS * l->ndigi; }

static void t1_start(ax25l_t *l, uint32_t now_ms)
{
	l->t1_on = true;
	l->t1_at = now_ms + t1_ms(l);
}

static void reset_numbers(ax25l_t *l)
{
	l->vs = l->va = l->vr = 0;
	l->tries = 0;
	l->t1_on = l->ack_due = l->rej_sent = l->peer_busy = false;
}

static void set_free(ax25l_t *l)
{
	reset_numbers(l);
	l->state = AX25L_FREE;
	l->tx_len = 0;
	l->tx_head = 0;
}

void ax25l_init(ax25l_t *l, const ax25_addr_t *me, const ax25l_io_t *io)
{
	memset(l, 0, sizeof(*l));
	if (me != NULL)
		l->me = *me;
	if (io != NULL)
		l->io = *io;
	set_free(l);
}

void ax25l_set_me(ax25l_t *l, const ax25_addr_t *me)
{
	if (l->state == AX25L_FREE)
		l->me = *me;
}

bool ax25l_connect(ax25l_t *l, const ax25_addr_t *peer, const ax25_addr_t *digi, uint8_t ndigi, uint32_t now_ms)
{
	if (l->state != AX25L_FREE || ndigi > AX25L_MAX_DIGIS || l->me.call[0] == 0)
		return false;
	set_free(l);
	l->peer = *peer;
	for (uint8_t i = 0; i < ndigi; i++)
		l->digi[i] = digi[i];
	l->ndigi = ndigi;
	l->state = AX25L_CONNECTING;
	send(l, C_SABM | PF, true, NULL, 0);
	t1_start(l, now_ms);
	return true;
}

void ax25l_disconnect(ax25l_t *l, uint32_t now_ms)
{
	if (l->state == AX25L_FREE || l->state == AX25L_DISCONNECTING)
		return;
	if (l->state == AX25L_CONNECTING) {	// nothing to end on the other side yet
		set_free(l);
		event(l, AX25L_EV_DISCONNECTED);
		return;
	}
	reset_numbers(l);
	l->tx_len = 0;
	l->state = AX25L_DISCONNECTING;
	send(l, C_DISC | PF, true, NULL, 0);
	t1_start(l, now_ms);
}

size_t ax25l_pending(const ax25l_t *l)
{
	size_t n = l->tx_len;
	for (uint8_t s = l->va; s != l->vs; s = (uint8_t)((s + 1u) & 7u))
		n += l->sent_len[s % AX25L_WINDOW];
	return n;
}

static void send_i(ax25l_t *l, uint8_t ns, bool poll)
{
	uint8_t slot = ns % AX25L_WINDOW;
	send(l, (uint8_t)((l->vr << 5) | (poll ? PF : 0u) | (ns << 1)), true, l->sent[slot], l->sent_len[slot]);
	l->ack_due = false;	// it carries our N(R)
}

// New I frames while the window has room
static void push(ax25l_t *l, uint32_t now_ms)
{
	while (l->state == AX25L_CONNECTED && !l->peer_busy && l->tx_len != 0 &&
	       ((l->vs - l->va) & 7u) < AX25L_WINDOW) {
		uint8_t slot = l->vs % AX25L_WINDOW;
		uint16_t n = l->tx_len < AX25L_PACLEN ? l->tx_len : (uint16_t)AX25L_PACLEN;
		for (uint16_t i = 0; i < n; i++)
			l->sent[slot][i] = l->tx[(l->tx_head + i) % AX25L_TXBUF];
		l->sent_len[slot] = (uint8_t)n;
		l->tx_head = (uint16_t)((l->tx_head + n) % AX25L_TXBUF);
		l->tx_len = (uint16_t)(l->tx_len - n);
		send_i(l, l->vs, false);
		l->vs = (uint8_t)((l->vs + 1u) & 7u);
		if (!l->t1_on)
			t1_start(l, now_ms);
	}
}

size_t ax25l_write(ax25l_t *l, const uint8_t *d, size_t n, uint32_t now_ms)
{
	if (l->state != AX25L_CONNECTED && l->state != AX25L_CONNECTING)
		return 0;
	size_t k = 0;
	while (k < n && l->tx_len < AX25L_TXBUF) {
		l->tx[(l->tx_head + l->tx_len) % AX25L_TXBUF] = d[k++];
		l->tx_len++;
	}
	push(l, now_ms);
	return k;
}

// Everything not yet acknowledged again, the last one asking for an answer
static void resend(ax25l_t *l)
{
	for (uint8_t s = l->va; s != l->vs; s = (uint8_t)((s + 1u) & 7u))
		send_i(l, s, ((s + 1u) & 7u) == l->vs);
}

// The other side's N(R): frames before it are through. False for a number we never sent
static bool take_nr(ax25l_t *l, uint8_t nr, uint32_t now_ms)
{
	if (((nr - l->va) & 7u) > ((l->vs - l->va) & 7u))
		return false;
	if (nr != l->va) {
		l->va = nr;
		l->tries = 0;
		if (l->va == l->vs)
			l->t1_on = false;
		else
			t1_start(l, now_ms);
	}
	return true;
}

static void ack(ax25l_t *l, bool final)
{
	send(l, (uint8_t)((l->vr << 5) | (final ? PF : 0u) | C_RR), false, NULL, 0);
	l->ack_due = false;
}

static bool to_me(const ax25l_t *l, const ax25_frame_t *f)
{
	if (!ax25_addr_equal(&f->dst, &l->me))
		return false;
	for (uint8_t i = 0; i < f->ndigi; i++)
		if (!f->digi[i].h)
			return false;	// still on its way through a digipeater
	return true;
}

static void take_incoming(ax25l_t *l, const ax25_frame_t *f)
{
	set_free(l);
	l->peer = f->src;
	l->peer.h = false;
	// the way back: the digipeaters in reverse order
	l->ndigi = f->ndigi <= AX25L_MAX_DIGIS ? f->ndigi : (uint8_t)AX25L_MAX_DIGIS;
	for (uint8_t i = 0; i < l->ndigi; i++)
		l->digi[i] = f->digi[f->ndigi - 1u - i];
	l->state = AX25L_CONNECTED;
}

bool ax25l_rx(ax25l_t *l, const ax25_frame_t *f, uint32_t now_ms)
{
	if (!to_me(l, f))
		return false;
	const uint8_t c = f->control;
	const bool pf = (c & PF) != 0;
	const bool from_peer = l->state != AX25L_FREE && ax25_addr_equal(&f->src, &l->peer);
	const uint8_t u = (uint8_t)(c & ~PF);

	if (u == C_SABM) {
		if (l->state == AX25L_FREE || from_peer) {
			const bool was = l->state == AX25L_CONNECTED && from_peer;
			const bool ours = l->state == AX25L_CONNECTING;
			if (l->state == AX25L_FREE) {
				take_incoming(l, f);
			} else {
				reset_numbers(l);	// a reset of the link, or both connecting at once
				l->state = AX25L_CONNECTED;
			}
			send(l, (uint8_t)(C_UA | (pf ? PF : 0u)), false, NULL, 0);
			if (!was)
				event(l, ours ? AX25L_EV_CONNECTED : AX25L_EV_INCOMING);
			return true;
		}
		return false;	// busy with another station: it gets no answer and tries again later
	}
	if (!from_peer)
		return false;
	switch (u) {
	case C_DISC:
		send(l, (uint8_t)(C_UA | (pf ? PF : 0u)), false, NULL, 0);
		set_free(l);
		event(l, AX25L_EV_DISCONNECTED);
		return true;
	case C_UA:
		if (l->state == AX25L_CONNECTING) {
			reset_numbers(l);
			l->state = AX25L_CONNECTED;
			event(l, AX25L_EV_CONNECTED);
			push(l, now_ms);
		} else if (l->state == AX25L_DISCONNECTING) {
			set_free(l);
			event(l, AX25L_EV_DISCONNECTED);
		}
		return true;
	case C_DM:
		if (l->state == AX25L_CONNECTING) {
			set_free(l);
			event(l, AX25L_EV_BUSY);
		} else {
			set_free(l);
			event(l, AX25L_EV_DISCONNECTED);
		}
		return true;
	case C_FRMR:
		set_free(l);
		event(l, AX25L_EV_DISCONNECTED);
		return true;
	default:
		break;
	}
	if (l->state != AX25L_CONNECTED)
		return true;
	const uint8_t nr = (uint8_t)(c >> 5);
	const bool command = f->dst.h && !f->src.h;
	if ((c & 1u) == 0) {	// I frame
		const uint8_t ns = (uint8_t)((c >> 1) & 7u);
		take_nr(l, nr, now_ms);
		if (ns == l->vr) {
			l->vr = (uint8_t)((l->vr + 1u) & 7u);
			l->rej_sent = false;
			if (f->info_len != 0 && l->io.data != NULL)
				l->io.data(f->info, f->info_len, l->io.ctx);
			if (pf) {
				ack(l, true);
			} else if (!l->ack_due) {
				l->ack_due = true;
				l->t2_at = now_ms + AX25L_T2_MS;
			}
		} else if (!l->rej_sent) {
			l->rej_sent = true;	// one gap, one REJ: from N(R) on again
			send(l, (uint8_t)((l->vr << 5) | (pf ? PF : 0u) | C_REJ), false, NULL, 0);
			l->ack_due = false;
		} else if (pf) {
			ack(l, true);
		}
		push(l, now_ms);
		return true;
	}
	if ((c & 3u) == 1u) {	// RR, RNR, REJ
		const uint8_t s = (uint8_t)(c & 0x0Fu);
		if (!take_nr(l, nr, now_ms))
			return true;
		l->peer_busy = s == C_RNR;
		if (command && pf)
			ack(l, true);
		if (s == C_REJ || (!command && pf && l->va != l->vs)) {
			resend(l);	// what it has not got yet
			if (l->va != l->vs)
				t1_start(l, now_ms);
		}
		push(l, now_ms);
	}
	return true;
}

void ax25l_tick(ax25l_t *l, uint32_t now_ms)
{
	if (l->state == AX25L_CONNECTED && l->ack_due && (int32_t)(now_ms - l->t2_at) >= 0)
		ack(l, false);
	if (!l->t1_on || (int32_t)(now_ms - l->t1_at) < 0)
		return;
	if (++l->tries >= AX25L_N2) {
		const bool closing = l->state == AX25L_DISCONNECTING;
		set_free(l);
		event(l, closing ? AX25L_EV_DISCONNECTED : AX25L_EV_TIMEOUT);
		return;
	}
	t1_start(l, now_ms);
	switch (l->state) {
	case AX25L_CONNECTING: send(l, C_SABM | PF, true, NULL, 0); break;
	case AX25L_DISCONNECTING: send(l, C_DISC | PF, true, NULL, 0); break;
	case AX25L_CONNECTED:
		if (l->va != l->vs)
			resend(l);
		else
			l->t1_on = false;
		break;
	default: l->t1_on = false; break;
	}
}

#endif
