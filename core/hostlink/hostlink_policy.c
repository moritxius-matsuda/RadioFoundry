// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// When the host link leaves hotspot mode (see hostlink.h). DTR is only an edge: a clear DTR from the start (MMDVMHost
// on Windows) never ends the session; a set DTR that drops (a POSIX host closing the port) does
// (docs/spec/mmdvm-protocol.md 5.1, test T-USB-2).
#include "hostlink/hostlink.h"

void hostlink_session_start(hostlink_session_t *s, bool connected)
{
	s->was_connected = connected;
}

hostlink_leave_t hostlink_session_check(hostlink_session_t *s, bool connected, bool present, bool exit_requested,
				       uint32_t idle_ms)
{
	bool dropped = s->was_connected && !connected;

	s->was_connected = connected;
	if (exit_requested) {
		return HOSTLINK_LEAVE_USER;
	}
	if (!present) {
		return HOSTLINK_LEAVE_GONE;
	}
	if (dropped) {
		return HOSTLINK_LEAVE_CLOSED;
	}
	if (idle_ms > HOSTLINK_HOTSPOT_IDLE_MS) {
		return HOSTLINK_LEAVE_IDLE;
	}
	return HOSTLINK_STAY;
}

bool hostlink_trial_failed(bool open, bool dropped, bool junk, uint32_t since_entry_ms)
{
	return !open && (dropped || junk || (since_entry_ms > HOSTLINK_HOTSPOT_OPEN_MS));
}

bool hostlink_tx_watch(hostlink_tx_watch_t *w, bool tx, bool hears, uint32_t now_ms)
{
	if (tx) {
		if (!w->in_tx) {
			w->in_tx = true;
			w->armed = w->armed || w->heard;	// a port with a host before this key-up, or one still watched
		}
		return false;
	}
	if (w->in_tx) {
		w->in_tx = false;
		w->end_ms = now_ms;
		w->unheard = false;		// the deaf time counts from the key-down
	}
	w->heard = hears;
	if (!w->armed) {
		return false;
	}
	if (hears) {
		w->armed = false;		// the host is back (or never left)
		return false;
	}
	if (!w->unheard) {
		w->unheard = true;
		w->unheard_ms = now_ms;
	}
	if (now_ms - w->unheard_ms >= HOSTLINK_TX_DEAF_MS) {
		w->armed = false;
		return true;
	}
	if (now_ms - w->end_ms >= HOSTLINK_TX_WATCH_MS) {
		w->armed = false;
	}
	return false;
}
