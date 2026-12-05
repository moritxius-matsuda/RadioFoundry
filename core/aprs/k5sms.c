// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// K5 SMS over DTMF (k5sms.h, docs/spec/k5sms.md)
#include <string.h>
#include "config.h"
#include "aprs/k5sms.h"

#if CONFIG_APRS_RX

static const char DIGITS[] = "0123456789ABCD*#";
// Rows then columns (ITU-T Q.23)
static const uint16_t TONES[8] = { 697, 770, 852, 941, 1209, 1336, 1477, 1633 };
// The nibble of each row / column pair (row * 4 + column): the keypad's layout
static const int8_t KEYPAD[16] = { 1, 2, 3, 10, 4, 5, 6, 11, 7, 8, 9, 12, 14, 0, 15, 13 };

// --- Packets ---

uint16_t k5sms_crc(const uint8_t *data, size_t n)
{
	uint16_t crc = 0xFFFFu;
	while (n-- != 0) {
		crc ^= (uint16_t)(*data++ << 8);
		for (int i = 0; i < 8; i++)
			crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
	}
	return crc;
}

static void pad(uint8_t *field, const char *call)
{
	for (unsigned i = 0; i < K5SMS_CALL_LEN; i++)
		field[i] = (uint8_t)(*call != '\0' ? *call++ : ' ');
}

void k5sms_build(uint8_t *pkt, uint8_t type, uint8_t id, const char *to, const char *from, const char *text,
		 size_t len)
{
	memset(pkt, 0, K5SMS_PACKET);
	pkt[0] = (uint8_t)(K5SMS_MAGIC & 0xFFu);
	pkt[1] = (uint8_t)(K5SMS_MAGIC >> 8);
	pkt[2] = type;
	pkt[3] = id;
	pad(&pkt[4], to);
	pad(&pkt[11], from);
	if (len > 51u)
		len = 51u;
	pkt[18] = (uint8_t)len;
	if (len != 0)
		memcpy(&pkt[19], text, len);
	uint16_t crc = k5sms_crc(pkt, K5SMS_DATA);
	pkt[70] = (uint8_t)(crc & 0xFFu);
	pkt[71] = (uint8_t)(crc >> 8);
}

size_t k5sms_digits(const uint8_t *pkt, char *out)
{
	size_t len = K5SMS_DATA;
	while (len != 0 && pkt[len - 1u] == 0)
		len--;
	size_t n = 0;
	for (size_t i = 0; i < len + 2u; i++) {
		uint8_t b = i < len ? pkt[i] : pkt[K5SMS_DATA + i - len];
		out[n++] = DIGITS[b >> 4];
		out[n++] = DIGITS[b & 15u];
	}
	out[n] = '\0';
	return n;
}

bool k5sms_unpack(const uint8_t *nib, size_t n, uint8_t *pkt)
{
	if ((n & 1u) != 0 || n < 12u || n > K5SMS_DIGITS_MAX)
		return false;
	size_t len = n / 2u - 2u;
	memset(pkt, 0, K5SMS_PACKET);
	for (size_t i = 0; i < n / 2u; i++) {
		uint8_t b = (uint8_t)(nib[2u * i] << 4 | (nib[2u * i + 1u] & 15u));
		pkt[i < len ? i : K5SMS_DATA + i - len] = b;
	}
	uint16_t crc = (uint16_t)(pkt[70] | pkt[71] << 8);
	return pkt[0] == (K5SMS_MAGIC & 0xFFu) && pkt[1] == (K5SMS_MAGIC >> 8) && k5sms_crc(pkt, K5SMS_DATA) == crc;
}

int k5sms_nibble(char digit)
{
	if (digit >= 'a' && digit <= 'd')
		digit = (char)(digit - 'a' + 'A');
	for (int i = 0; i < 16; i++)
		if (DIGITS[i] == digit)
			return i;
	return -1;
}

bool k5sms_call(char *out, const uint8_t *field)
{
	unsigned n = K5SMS_CALL_LEN;
	while (n != 0 && field[n - 1u] == ' ')
		n--;
	for (unsigned i = 0; i < n; i++) {
		char c = (char)field[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/'))
			return false;
		out[i] = c;
	}
	out[n] = '\0';
	return n != 0;
}

// --- DTMF decoder ---

// cos(x) for the coefficients, once at the start (no maths library on every radio)
static double cos_approx(double x)
{
	const double pi = 3.14159265358979323846;
	while (x > pi)
		x -= 2.0 * pi;
	while (x < -pi)
		x += 2.0 * pi;
	double x2 = x * x, term = 1.0, sum = 1.0;
	for (int k = 1; k < 12; k++) {
		term *= -x2 / (double)((2 * k - 1) * (2 * k));
		sum += term;
	}
	return sum;
}

void k5sms_dtmf_init(k5sms_dtmf_t *d, uint32_t rate_hz)
{
	memset(d, 0, sizeof(*d));
	d->rate = rate_hz != 0 ? rate_hz : 8000u;
	d->block = (uint16_t)(d->rate / 80u);	// 12.5 ms: three in the shortest tone, two in the shortest pause
	for (int i = 0; i < 8; i++)
		d->coef[i] = (int32_t)(2.0 * cos_approx(2.0 * 3.14159265358979323846 * TONES[i] / (double)d->rate) * 16384.0);
	d->last = d->held = -1;
}

static int64_t power(const k5sms_dtmf_t *d, int i)
{
	int64_t s1 = d->s1[i], s2 = d->s2[i];
	return s1 * s1 + s2 * s2 - ((int64_t)d->coef[i] * s1 / 16384) * s2;
}

int k5sms_dtmf_block(k5sms_dtmf_t *d)
{
	int64_t p[8];
	for (int i = 0; i < 8; i++)
		p[i] = power(d, i);
	int r = 0, c = 4;
	for (int i = 1; i < 4; i++) {
		if (p[i] > p[r])
			r = i;
		if (p[4 + i] > p[c])
			c = 4 + i;
	}
	int64_t en = (int64_t)d->energy * d->n;
	bool ok = d->energy >= (uint64_t)200u * 200u * d->n;	// not silence (rms 200 of 32768)
	ok = ok && p[r] * 16 >= en && p[c] * 16 >= en;		// both tones there
	ok = ok && (p[r] + p[c]) * 10 >= en * 3;		// and most of the signal (not speech or noise)
	ok = ok && p[r] <= p[c] * 8 && p[c] <= p[r] * 8;	// twist within 9 dB
	for (int i = 0; i < 4 && ok; i++) {
		if (i != r && p[i] * 4 > p[r])
			ok = false;		// one row, clearly
		if (4 + i != c && p[4 + i] * 4 > p[c])
			ok = false;		// one column
	}
	memset(d->s1, 0, sizeof(d->s1));
	memset(d->s2, 0, sizeof(d->s2));
	d->energy = 0;
	d->n = 0;
	return ok ? KEYPAD[r * 4 + (c - 4)] : -1;
}

void k5sms_dtmf_feed(k5sms_dtmf_t *d, const int16_t *s, size_t n, void (*digit)(int nibble, void *ctx), void *ctx)
{
	for (size_t k = 0; k < n; k++) {
		int32_t x = s[k];
		for (int i = 0; i < 8; i++) {
			int32_t v = x + (int32_t)(((int64_t)d->coef[i] * d->s1[i]) >> 14) - d->s2[i];
			d->s2[i] = d->s1[i];
			d->s1[i] = v;
		}
		d->energy += (uint64_t)((int64_t)x * x);
		if (++d->n < d->block)
			continue;
		int r = k5sms_dtmf_block(d);
		d->quiet = r >= 0 ? 0 : d->quiet + d->block;
		if (r >= 0 && r == d->last) {
			if (d->agree < 255u)
				d->agree++;
		} else {
			d->agree = r >= 0 ? 1u : 0u;
		}
		if (r < 0 && d->last < 0)
			d->held = -1;		// two blocks without it: the next digit may be the same again
		d->last = (int8_t)r;
		if (r >= 0 && d->agree >= 2u && d->held != r) {
			d->held = (int8_t)r;
			if (digit != NULL)
				digit(r, ctx);
		}
	}
}

// --- The engine ---

static struct {
	k5sms_inbox_fn inbox;
	// UI -> radio task hand-off
	uint8_t req;
	char req_to[K5SMS_CALL_LEN + 1];
	char req_text[K5SMS_TEXT_MAX + 1];
	k5sms_view_t v;
	char me[K5SMS_CALL_LEN + 1];
	uint32_t rand;
	// Our message
	bool out_active, wait_ack;
	uint8_t out_id, out_len;
	char out_text[K5SMS_TEXT_MAX + 1];
	uint32_t next_ms, sent_ms;
	// An answer we owe
	bool ack_active;
	uint8_t ack_id;
	char ack_to[K5SMS_CALL_LEN + 1];
	uint32_t ack_at;
	uint8_t sending;	// 0, 1 our message, 2 an answer
	// Receive
	bool rx_on;
	k5sms_dtmf_t dtmf;
	uint8_t nib[K5SMS_DIGITS_MAX];
	uint16_t nn;
	struct {
		uint8_t id;
		char from[K5SMS_CALL_LEN + 1];
	} seen[8];
	uint8_t seen_next;
} k;

void k5sms_init(k5sms_inbox_fn inbox)
{
	memset(&k, 0, sizeof(k));
	k.inbox = inbox;
}

static bool call_ok(const char *c, size_t min)
{
	size_t n = strlen(c);
	if (n < min || n > K5SMS_CALL_LEN)
		return false;
	for (size_t i = 0; i < n; i++)
		if (!((c[i] >= 'A' && c[i] <= 'Z') || (c[i] >= '0' && c[i] <= '9') || c[i] == '/'))
			return false;
	return true;
}

bool k5sms_send(const char *to, const char *text)
{
	char t[K5SMS_CALL_LEN + 1];
	size_t n = 0;
	for (; to[n] != '\0' && to[n] != '-' && n < K5SMS_CALL_LEN; n++)	// an APRS SSID is not part of it
		t[n] = (to[n] >= 'a' && to[n] <= 'z') ? (char)(to[n] - 'a' + 'A') : to[n];
	t[n] = '\0';
	if (!call_ok(t, 3) || text == NULL || text[0] == '\0' || __atomic_load_n(&k.req, __ATOMIC_ACQUIRE) != 0 ||
	    k.v.state == K5SMS_SENDING || k.v.state == K5SMS_WAITING)
		return false;
	memcpy(k.req_to, t, sizeof(t));
	size_t m = 0;
	for (; text[m] != '\0' && m < K5SMS_TEXT_MAX; m++)
		k.req_text[m] = ((uint8_t)text[m] >= 0x20u && (uint8_t)text[m] < 0x7Fu) ? text[m] : '?';
	k.req_text[m] = '\0';
	__atomic_store_n(&k.req, 1, __ATOMIC_RELEASE);
	return true;
}

void k5sms_get_view(k5sms_view_t *v)
{
	*v = k.v;
	if (__atomic_load_n(&k.req, __ATOMIC_ACQUIRE) != 0)
		v->state = K5SMS_SENDING;
}

static uint8_t next_id(uint32_t now_ms)
{
	k.rand = (k.rand ^ now_ms) * 1103515245u + 12345u;
	return (uint8_t)(k.rand >> 16);
}

void k5sms_tick(const char *me, uint32_t now_ms)
{
	size_t n = 0;
	for (; me != NULL && me[n] != '\0' && me[n] != '-' && n < K5SMS_CALL_LEN; n++)
		k.me[n] = me[n];
	k.me[n] = '\0';
	if (!call_ok(k.me, 3))
		k.me[0] = '\0';
	if (__atomic_load_n(&k.req, __ATOMIC_ACQUIRE) != 0 && k.sending == 0) {
		memcpy(k.v.to, k.req_to, sizeof(k.v.to));
		memcpy(k.out_text, k.req_text, sizeof(k.out_text));
		k.out_len = (uint8_t)strlen(k.out_text);
		k.out_id = next_id(now_ms);
		k.out_active = k.me[0] != '\0';
		k.wait_ack = false;
		k.next_ms = now_ms;
		k.v.tries = 0;
		k.v.state = k.out_active ? K5SMS_SENDING : K5SMS_FAILED;
		__atomic_store_n(&k.req, 0, __ATOMIC_RELEASE);
	}
	if (k.out_active && k.wait_ack && now_ms - k.sent_ms >= K5SMS_ACK_WAIT_MS) {
		k.wait_ack = false;
		if (k.v.tries < K5SMS_TRIES) {
			k.next_ms = now_ms;	// again
			k.v.state = K5SMS_SENDING;
		} else {
			k.out_active = false;
			k.v.state = K5SMS_FAILED;
		}
	}
}

static void packet_in(const uint8_t *p, uint32_t now_ms)
{
	char to[K5SMS_CALL_LEN + 1], from[K5SMS_CALL_LEN + 1];
	uint8_t type = p[2], id = p[3];
	if (type == K5SMS_TEST || !k5sms_call(to, &p[4]) || !k5sms_call(from, &p[11]))
		return;
	if (k.me[0] != '\0' && strcmp(from, k.me) == 0)
		return;		// our own, back from a repeater
	bool for_me = k.me[0] != '\0' && strcmp(to, k.me) == 0;
	bool to_all = strcmp(to, "ALL") == 0;
	if (type == K5SMS_ACK || type == K5SMS_NAK || type == K5SMS_NETACK) {
		if (for_me && k.out_active && k.wait_ack && id == k.out_id && strcmp(from, k.v.to) == 0) {
			k.out_active = k.wait_ack = false;
			k.v.state = type == K5SMS_NAK ? K5SMS_FAILED : K5SMS_DELIVERED;
		}
		return;
	}
	if (type != K5SMS_MSG || p[18] > K5SMS_TEXT_MAX)
		return;
	if (for_me) {		// answered again for a repeat: our first answer may have been lost
		k.ack_active = true;
		k.ack_id = id;
		memcpy(k.ack_to, from, sizeof(k.ack_to));
		k.ack_at = now_ms + K5SMS_ACK_DELAY_MS;
	}
	if (!for_me && !to_all)
		return;
	for (unsigned i = 0; i < 8u; i++)
		if (k.seen[i].id == id && strcmp(k.seen[i].from, from) == 0)
			return;
	k.seen[k.seen_next].id = id;
	memcpy(k.seen[k.seen_next].from, from, sizeof(from));
	k.seen_next = (uint8_t)((k.seen_next + 1u) % 8u);
	char text[K5SMS_TEXT_MAX + 1];
	unsigned n = p[18];
	for (unsigned i = 0; i < n; i++) {
		char c = (char)p[19 + i];
		text[i] = (c >= 0x20 && c < 0x7F) ? c : '?';
	}
	text[n] = '\0';
	k.v.rx_msgs++;
	if (k.inbox != NULL)
		k.inbox(from, text, to_all, now_ms);
}

static void end_packet(uint32_t now_ms)
{
	if (k.nn == 0)
		return;
	uint8_t p[K5SMS_PACKET];
	k.v.rx_packets++;
	if (k5sms_unpack(k.nib, k.nn, p))
		packet_in(p, now_ms);
	else
		k.v.rx_bad++;
	k.nn = 0;
}

static void on_digit(int nibble, void *ctx)
{
	(void)ctx;
	if (k.nn < K5SMS_DIGITS_MAX)
		k.nib[k.nn++] = (uint8_t)nibble;
	else
		k.nn = 0;	// longer than any packet: noise
}

void k5sms_rx_start(uint32_t rate_hz)
{
	k5sms_dtmf_init(&k.dtmf, rate_hz);
	k.nn = 0;
	k.rx_on = true;
}

void k5sms_rx_audio(const int16_t *s, size_t n, uint32_t now_ms)
{
	if (!k.rx_on)
		return;
	k5sms_dtmf_feed(&k.dtmf, s, n, on_digit, NULL);
	if (k.nn != 0 && k.dtmf.quiet >= k.dtmf.rate / (1000u / K5SMS_END_MS))
		end_packet(now_ms);
}

void k5sms_rx_stop(void)
{
	k.rx_on = false;
	k.nn = 0;
}

bool k5sms_tx_pending(uint32_t now_ms)
{
	if (k.me[0] == '\0' || k.sending != 0 || k.nn != 0)
		return false;	// no callsign, or a packet is coming in
	return (k.ack_active && (int32_t)(now_ms - k.ack_at) >= 0) ||
	       (k.out_active && !k.wait_ack && (int32_t)(now_ms - k.next_ms) >= 0);
}

size_t k5sms_tx_take(char *out, uint32_t now_ms)
{
	if (!k5sms_tx_pending(now_ms))
		return 0;
	uint8_t p[K5SMS_PACKET];
	if (k.ack_active && (int32_t)(now_ms - k.ack_at) >= 0) {
		k5sms_build(p, K5SMS_ACK, k.ack_id, k.ack_to, k.me, NULL, 0);
		k.ack_active = false;
		k.sending = 2;
	} else {
		k5sms_build(p, K5SMS_MSG, k.out_id, k.v.to, k.me, k.out_text, k.out_len);
		k.sending = 1;
	}
	return k5sms_digits(p, out);
}

void k5sms_tx_done(bool sent, uint32_t now_ms)
{
	if (k.sending == 1) {
		if (sent) {
			k.v.tries++;
			k.v.tx_packets++;
			if (strcmp(k.v.to, "ALL") == 0) {	// nobody answers a message to everyone
				k.out_active = false;
				k.v.state = K5SMS_DELIVERED;
			} else {
				k.wait_ack = true;
				k.sent_ms = now_ms;
				k.v.state = K5SMS_WAITING;
			}
		} else {
			k.next_ms = now_ms + 2000u;	// the channel was busy or the key refused: later
		}
	} else if (k.sending == 2 && sent) {
		k.v.tx_packets++;
	}
	k.sending = 0;
}

#endif
