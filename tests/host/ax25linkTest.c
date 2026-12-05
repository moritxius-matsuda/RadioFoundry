// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// AX.25 connected mode (core/aprs/ax25link.c) between two stations over a lossy loop: connect and incoming connect,
// data both ways in order across the window, a lost I frame (REJ, T1), a station that never answers, a refused
// connect (DM), disconnect from either side, and frames still on their way through a digipeater
#include <stdio.h>
#include <string.h>
#include "aprs/ax25.h"
#include "aprs/ax25link.h"

static int fails;
#define CHECK(c)                                                                                                       \
	do {                                                                                                           \
		if (!(c)) {                                                                                            \
			printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                             \
			fails++;                                                                                       \
		}                                                                                                      \
	} while (0)

// One station: its link, what came in, its events, and the frames it sent and not yet delivered
typedef struct {
	ax25l_t l;
	uint8_t rx[4096];
	size_t rx_n;
	ax25l_event_t ev[16];
	int nev;
	uint8_t q[32][AX25L_FRAME_MAX];
	size_t qn[32];
	int nq;
	int sent;
} st_t;

static st_t A, B;
static int drop_next_i;		// drop this many of A's next I frames
static int drop_all_b;		// B is gone: everything to it is lost

static void out(const uint8_t *f, size_t n, void *ctx)
{
	st_t *s = ctx;
	s->sent++;
	if (s->nq < 32) {
		memcpy(s->q[s->nq], f, n);
		s->qn[s->nq++] = n;
	}
}

static void data(const uint8_t *d, size_t n, void *ctx)
{
	st_t *s = ctx;
	memcpy(s->rx + s->rx_n, d, n);
	s->rx_n += n;
}

static void event(ax25l_event_t ev, void *ctx)
{
	st_t *s = ctx;
	if (s->nev < 16)
		s->ev[s->nev++] = ev;
}

static void setup(st_t *s, const char *call)
{
	memset(s, 0, sizeof(*s));
	ax25_addr_t me;
	ax25_addr_parse(call, strlen(call), &me);
	const ax25l_io_t io = { out, data, event, s };
	ax25l_init(&s->l, &me, &io);
}

static ax25_addr_t addr(const char *c)
{
	ax25_addr_t a;
	ax25_addr_parse(c, strlen(c), &a);
	return a;
}

// Everything queued goes to the other station (a frame on the air reaches the other side; drops as set)
static int pump(uint32_t now)
{
	int moved = 0;
	for (int round = 0; round < 50; round++) {
		int any = 0;
		st_t *from[2] = { &A, &B }, *to[2] = { &B, &A };
		for (int k = 0; k < 2; k++) {
			st_t *s = from[k];
			int nq = s->nq;
			uint8_t q[32][AX25L_FRAME_MAX];
			size_t qn[32];
			memcpy(q, s->q, sizeof q);
			memcpy(qn, s->qn, sizeof qn);
			s->nq = 0;
			for (int i = 0; i < nq; i++) {
				ax25_frame_t f;
				CHECK(ax25_decode(q[i], qn[i], &f));
				any = 1;
				moved++;
				if (k == 0 && drop_all_b)
					continue;
				if (k == 0 && (f.control & 1u) == 0 && drop_next_i > 0) {
					drop_next_i--;
					continue;
				}
				ax25l_rx(&to[k]->l, &f, now);
			}
		}
		if (!any)
			break;
	}
	return moved;
}

static void run(uint32_t *now, uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += 100u) {
		*now += 100u;
		ax25l_tick(&A.l, *now);
		ax25l_tick(&B.l, *now);
		pump(*now);
	}
}

static void test_connect_and_data(void)
{
	uint32_t now = 1000;
	setup(&A, "DF5LC");
	setup(&B, "DB0ABC-1");
	ax25_addr_t peer = addr("DB0ABC-1");
	CHECK(ax25l_connect(&A.l, &peer, NULL, 0, now));
	CHECK(A.l.state == AX25L_CONNECTING);
	CHECK(!ax25l_connect(&A.l, &peer, NULL, 0, now));	// one at a time
	pump(now);
	CHECK(A.l.state == AX25L_CONNECTED && B.l.state == AX25L_CONNECTED);
	CHECK(A.nev == 1 && A.ev[0] == AX25L_EV_CONNECTED);
	CHECK(B.nev == 1 && B.ev[0] == AX25L_EV_INCOMING);
	CHECK(ax25_addr_equal(&B.l.peer, &A.l.me));

	// 700 bytes: more than the window of four 128-byte frames
	uint8_t msg[700];
	for (size_t i = 0; i < sizeof msg; i++)
		msg[i] = (uint8_t)('A' + i % 26u);
	CHECK(ax25l_write(&A.l, msg, sizeof msg, now) == AX25L_TXBUF);
	run(&now, 3000);
	CHECK(ax25l_write(&A.l, msg + AX25L_TXBUF, sizeof msg - AX25L_TXBUF, now) == sizeof msg - AX25L_TXBUF);
	run(&now, 5000);
	CHECK(B.rx_n == sizeof msg && memcmp(B.rx, msg, sizeof msg) == 0);
	CHECK(ax25l_pending(&A.l) == 0);

	// the other way, and a lost frame on the way: REJ or T1 brings it again, in order
	ax25l_write(&B.l, (const uint8_t *)"HELLO\r", 6, now);
	run(&now, 3000);
	CHECK(A.rx_n == 6 && memcmp(A.rx, "HELLO\r", 6) == 0);
	B.rx_n = 0;
	drop_next_i = 1;
	ax25l_write(&A.l, msg, 300, now);
	run(&now, 20000);
	CHECK(B.rx_n == 300 && memcmp(B.rx, msg, 300) == 0);
	CHECK(ax25l_pending(&A.l) == 0);

	// B ends it
	ax25l_disconnect(&B.l, now);
	run(&now, 1000);
	CHECK(A.l.state == AX25L_FREE && B.l.state == AX25L_FREE);
	CHECK(A.ev[A.nev - 1] == AX25L_EV_DISCONNECTED && B.ev[B.nev - 1] == AX25L_EV_DISCONNECTED);
}

static void test_lost_station(void)
{
	uint32_t now = 1000;
	setup(&A, "DF5LC");
	setup(&B, "DB0ABC");
	ax25_addr_t peer = addr("DB0ABC");
	drop_all_b = 1;
	CHECK(ax25l_connect(&A.l, &peer, NULL, 0, now));
	run(&now, AX25L_T1_MS * (AX25L_N2 + 1u));
	CHECK(A.l.state == AX25L_FREE);
	CHECK(A.nev == 1 && A.ev[0] == AX25L_EV_TIMEOUT);
	CHECK(A.sent == (int)AX25L_N2);	// the SABM and its repeats
	drop_all_b = 0;

	// connected, then the station goes away: the link gives up after N2 tries
	setup(&A, "DF5LC");
	setup(&B, "DB0ABC");
	ax25l_connect(&A.l, &peer, NULL, 0, now);
	pump(now);
	CHECK(A.l.state == AX25L_CONNECTED);
	drop_all_b = 1;
	ax25l_write(&A.l, (const uint8_t *)"X\r", 2, now);
	run(&now, AX25L_T1_MS * (AX25L_N2 + 1u));
	CHECK(A.l.state == AX25L_FREE && A.ev[A.nev - 1] == AX25L_EV_TIMEOUT);
	drop_all_b = 0;
}

static void test_refused_and_digis(void)
{
	uint32_t now = 1000;
	setup(&A, "DF5LC");
	setup(&B, "DB0ABC");
	ax25_addr_t peer = addr("DB0ABC");
	ax25l_connect(&A.l, &peer, NULL, 0, now);
	A.nq = 0;
	// a DM answer: busy
	ax25_frame_t f;
	memset(&f, 0, sizeof f);
	f.dst = addr("DF5LC");
	f.src = addr("DB0ABC");
	f.control = 0x1F;	// DM F=1
	CHECK(ax25l_rx(&A.l, &f, now));
	CHECK(A.l.state == AX25L_FREE && A.nev == 1 && A.ev[0] == AX25L_EV_BUSY);

	// a connect through a digipeater not yet repeated is not ours yet; repeated, it is, and the way back reverses
	setup(&A, "DF5LC");
	memset(&f, 0, sizeof f);
	f.dst = addr("DF5LC");
	f.src = addr("DB0ABC");
	f.digi[0] = addr("DB0RPT");
	f.digi[1] = addr("DB0XYZ");
	f.ndigi = 2;
	f.control = 0x3F;	// SABM P=1
	f.dst.h = true;
	CHECK(!ax25l_rx(&A.l, &f, now));
	CHECK(A.l.state == AX25L_FREE);
	f.digi[0].h = f.digi[1].h = true;
	CHECK(ax25l_rx(&A.l, &f, now));
	CHECK(A.l.state == AX25L_CONNECTED && A.ev[0] == AX25L_EV_INCOMING);
	CHECK(A.l.ndigi == 2 && strcmp(A.l.digi[0].call, "DB0XYZ") == 0 && strcmp(A.l.digi[1].call, "DB0RPT") == 0);
	// the UA went out with the F bit, as a response, without a PID
	ax25_frame_t ua;
	CHECK(A.nq == 1 && ax25_decode(A.q[0], A.qn[0], &ua));
	CHECK(ua.control == 0x73 && !ua.dst.h && ua.src.h && ua.ndigi == 2);
	CHECK(A.qn[0] == 4u * AX25_ADDR_BYTES + 1u);

	// a second station while busy gets no answer
	A.nq = 0;
	f.src = addr("DL1ABC");
	CHECK(!ax25l_rx(&A.l, &f, now));
	CHECK(A.nq == 0 && A.l.state == AX25L_CONNECTED);

	// a poll gets an RR with the F bit
	memset(&f, 0, sizeof f);
	f.dst = addr("DF5LC");
	f.src = addr("DB0ABC");
	f.digi[0] = addr("DB0RPT");
	f.digi[1] = addr("DB0XYZ");
	f.digi[0].h = f.digi[1].h = true;
	f.ndigi = 2;
	f.dst.h = true;
	f.control = 0x11;	// RR P=1, N(R) 0
	CHECK(ax25l_rx(&A.l, &f, now));
	CHECK(A.nq == 1 && ax25_decode(A.q[0], A.qn[0], &ua) && ua.control == 0x11 && ua.src.h);

	// a DISC: UA, free
	A.nq = 0;
	f.control = 0x53;	// DISC P=1
	CHECK(ax25l_rx(&A.l, &f, now));
	CHECK(A.l.state == AX25L_FREE && A.ev[A.nev - 1] == AX25L_EV_DISCONNECTED);
	CHECK(A.nq == 1 && ax25_decode(A.q[0], A.qn[0], &ua) && ua.control == 0x73);
}

static void test_codec(void)
{
	// S and U frames carry no PID; I and UI frames do
	CHECK(!ax25_has_pid(0x2F) && !ax25_has_pid(0x01) && !ax25_has_pid(0x63));
	CHECK(ax25_has_pid(0x03) && ax25_has_pid(0x13) && ax25_has_pid(0x00) && ax25_has_pid(0xE2));
	ax25_frame_t f, g;
	uint8_t buf[64];
	memset(&f, 0, sizeof f);
	f.dst = addr("DB0ABC");
	f.src = addr("DF5LC-7");
	f.control = 0x21;	// RR N(R) 1
	size_t n = ax25_encode(&f, buf, sizeof buf);
	CHECK(n == 15);
	CHECK(ax25_decode(buf, n, &g) && g.control == 0x21 && g.info_len == 0 && g.src.ssid == 7);
	f.control = 0x00;	// I frame
	f.pid = AX25_PID_NONE;
	f.info = (const uint8_t *)"hi";
	f.info_len = 2;
	n = ax25_encode(&f, buf, sizeof buf);
	CHECK(n == 18);
	CHECK(ax25_decode(buf, n, &g) && g.pid == AX25_PID_NONE && g.info_len == 2 && memcmp(g.info, "hi", 2) == 0);
}

int main(void)
{
	test_codec();
	test_connect_and_data();
	test_lost_station();
	test_refused_and_digis();
	printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
	return fails ? 1 : 0;
}
