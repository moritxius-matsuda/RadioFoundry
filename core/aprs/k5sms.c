// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 DF5LC (mallu)
// K5 SMS over DTMF (k5sms.h, docs/spec/k5sms.md)
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "aprs/k5sms.h"
#include "aprs/k5fsk.h"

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
	// Both tones there and most of the signal (not speech or noise). The column tone can arrive well below the row
	// tone: a handheld's tone generator feeds the modulator after its pre-emphasis, and the receiver's de-emphasis then
	// takes about 7 dB more off 1633 Hz than off 697 Hz. A 9 dB twist limit lost most digits of such a sender
	ok = ok && p[r] * 64 >= en && p[c] * 64 >= en;
	ok = ok && (p[r] + p[c]) * 10 >= en * 3;
	ok = ok && p[r] <= p[c] * 20 && p[c] <= p[r] * 20;	// twist within 13 dB either way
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

// Tone and pause per speed (K5SMS_OPT_SPEED): normal, fast, slow, as the mallu firmware's DTMF Speed
static const uint8_t TONE_MS[3] = { 70, 50, 100 };
static const uint8_t GAP_MS[3] = { 60, 40, 100 };

static struct {
	k5sms_inbox_fn inbox;
	uint8_t opts;
	// UI -> radio task hand-off
	uint8_t req;
	char req_to[K5SMS_CALL_LEN + 1];
	char req_text[K5SMS_TEXT_MAX + 2 * K5SMS_CALL_LEN + 5];	// room for "[VIA1,VIA2] " in front
	k5sms_view_t v;
	char me[K5SMS_CALL_LEN + 1];
	uint32_t rand;
	// The packet we send and want answered: ours, or one passed on as a digipeater (out_digi)
	bool out_active, wait_ack, out_digi;
	uint8_t out_type, out_id, out_len, out_tries;
	char out_to[K5SMS_CALL_LEN + 1];
	char out_from[K5SMS_CALL_LEN + 1];	// the writer of a packet passed on, "" = us
	char ack_from[K5SMS_CALL_LEN + 1];	// who answers it: the receiver or the next digipeater
	char out_text[51];
	uint32_t next_ms, sent_ms;
	// An answer we owe
	bool ack_active;
	uint8_t ack_type, ack_id;
	char ack_to[K5SMS_CALL_LEN + 1];
	uint32_t ack_at;
	uint8_t sending;	// 0, 1 our packet, 2 an answer
	// The Internet answer coming in (NET parts): its gateway, size and the parts we have
	char net_from[K5SMS_CALL_LEN + 1];
	uint8_t net_count, net_id;
	uint32_t net_got;
	// Receive
	bool rx_on;
	k5sms_dtmf_t dtmf;
	uint8_t nib[K5SMS_DIGITS_MAX];
	uint16_t nn;
	k5fsk_rx_t fsk;
	uint8_t fsk_order;	// K5FSK_V_LOWFIRST / LSBFIRST we send with: what we last heard, else the one the tries reached
	bool fsk_heard;		// fsk_order came from a frame we heard
	uint8_t test_variant;	// k5sms_test_variant: 0-7 fixed, else found by itself
	bool fsk_flip;		// we send FSK inverted (K5FSK_V_INVERT)
	bool fsk_sure;		// an FSK packet of ours got its ACK: the polarity in use is right
	bool sent_fsk;		// our last try went out as FSK
	bool fsk_hold;		// a frame is coming in: we keep quiet until fsk_until at most
	uint32_t fsk_until;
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
	k.v.fsk_variant = K5SMS_FSK_NONE;
	k.test_variant = 0xFFu;
}

void k5sms_test_variant(uint8_t v)
{
	k.test_variant = v;
}

void k5sms_set_opts(uint8_t opts)
{
	k.opts = opts;
}

static uint8_t speed(void)
{
	uint8_t s = k.opts & K5SMS_OPT_SPEED;
	return s < 3u ? s : 0u;
}

uint32_t k5sms_tone_ms(void)
{
	return TONE_MS[speed()];
}

uint32_t k5sms_gap_ms(void)
{
	return GAP_MS[speed()];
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

// A callsign from s up to one of the stop characters, upper case; returns its length (0 when too long)
static size_t take_call(char *out, const char *s, const char *stop)
{
	size_t n = 0;
	for (; s[n] != '\0' && strchr(stop, s[n]) == NULL; n++) {
		if (n >= K5SMS_CALL_LEN)
			return 0;
		out[n] = (s[n] >= 'a' && s[n] <= 'z') ? (char)(s[n] - 'a' + 'A') : s[n];
	}
	out[n] = '\0';
	return n;
}

size_t k5sms_parse_path(const char *text, char v1[K5SMS_CALL_LEN + 1], char v2[K5SMS_CALL_LEN + 1])
{
	v1[0] = v2[0] = '\0';
	if (text[0] != '[')
		return 0;
	size_t i = 1, n = take_call(v1, &text[i], ",]");
	if (!call_ok(v1, 3))
		return 0;
	i += n;
	if (text[i] == ',') {
		i++;
		n = take_call(v2, &text[i], "]");
		if (!call_ok(v2, 3))
			return 0;
		i += n;
	}
	if (text[i] != ']' || text[i + 1] != ' ') {
		v1[0] = v2[0] = '\0';
		return 0;
	}
	return i + 2;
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
	for (; text[m] != '\0' && m < sizeof k.req_text - 1u; m++)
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

static void pad_text(char *field, const char *call)
{
	for (unsigned i = 0; i < K5SMS_CALL_LEN; i++)
		field[i] = *call != '\0' ? *call++ : ' ';
}

// The user's message: a MSG, or a PATH when the text starts with "[VIA1] " or "[VIA1,VIA2] "
static void take_request(uint32_t now_ms)
{
	char v1[K5SMS_CALL_LEN + 1], v2[K5SMS_CALL_LEN + 1];
	size_t skip = strcmp(k.req_to, "ALL") != 0 ? k5sms_parse_path(k.req_text, v1, v2) : 0u;
	memcpy(k.out_to, k.req_to, sizeof(k.out_to));
	memcpy(k.v.to, k.req_to, sizeof(k.v.to));
	if (skip != 0) {
		size_t len = strlen(&k.req_text[skip]), max = 51u - K5SMS_PATH_HEAD;
		if (len > max)
			len = max;
		pad_text(k.out_text, v1);
		pad_text(&k.out_text[7], v2);
		k.out_text[14] = 0;	// hop: from the writer
		memcpy(&k.out_text[K5SMS_PATH_HEAD], &k.req_text[skip], len);
		k.out_len = (uint8_t)(K5SMS_PATH_HEAD + len);
		k.out_type = K5SMS_PATH;
		memcpy(k.ack_from, v1, sizeof(k.ack_from));
	} else {
		size_t len = strlen(k.req_text);
		k.out_len = (uint8_t)(len < K5SMS_TEXT_MAX ? len : K5SMS_TEXT_MAX);
		memcpy(k.out_text, k.req_text, k.out_len);
		k.out_type = K5SMS_MSG;
		memcpy(k.ack_from, k.req_to, sizeof(k.ack_from));
	}
	k.out_from[0] = '\0';
	k.out_digi = false;
	k.out_id = next_id(now_ms);
	k.out_active = k.me[0] != '\0';
	k.wait_ack = false;
	k.next_ms = now_ms;
	k.out_tries = 0;
	k.v.tries = 0;
	k.v.state = k.out_active ? K5SMS_SENDING : K5SMS_FAILED;
}

static void finish(k5sms_state_t state)
{
	k.out_active = k.wait_ack = false;
	if (!k.out_digi)
		k.v.state = state;
	k.out_digi = false;
}

void k5sms_tick(const char *me, uint32_t now_ms)
{
	size_t n = 0;
	for (; me != NULL && me[n] != '\0' && me[n] != '-' && n < K5SMS_CALL_LEN; n++)
		k.me[n] = me[n];
	k.me[n] = '\0';
	if (!call_ok(k.me, 3))
		k.me[0] = '\0';
	if (__atomic_load_n(&k.req, __ATOMIC_ACQUIRE) != 0 && k.sending == 0 && !k.out_active) {
		take_request(now_ms);
		__atomic_store_n(&k.req, 0, __ATOMIC_RELEASE);
	}
	if (k.out_active && k.wait_ack && now_ms - k.sent_ms >= K5SMS_ACK_WAIT_MS) {
		k.wait_ack = false;
		// No answer to FSK: the other chip may hear our deviation the wrong way round (the polarity of what we hear
		// says nothing about it), or, before we heard one, take its words in another byte or bit order. Until one
		// gets through, every try that went unanswered turns the polarity over, and every second one the order
		if (k.sent_fsk && !k.fsk_sure) {
			k.fsk_flip = !k.fsk_flip;
			if (!k.fsk_flip && !k.fsk_heard)
				k.fsk_order = (uint8_t)((k.fsk_order + 1u) & (K5FSK_V_LOWFIRST | K5FSK_V_LSBFIRST));
		}
		if (k.out_tries < K5SMS_TRIES) {
			k.next_ms = now_ms;	// again
			if (!k.out_digi)
				k.v.state = K5SMS_SENDING;
		} else {
			finish(K5SMS_FAILED);
		}
	}
}

static bool seen_before(uint8_t id, const char *from)
{
	for (unsigned i = 0; i < 8u; i++)
		if (k.seen[i].id == id && strcmp(k.seen[i].from, from) == 0)
			return true;
	return false;
}

static void remember(uint8_t id, const char *from)
{
	k.seen[k.seen_next].id = id;
	memcpy(k.seen[k.seen_next].from, from, sizeof(k.seen[0].from));
	k.seen_next = (uint8_t)((k.seen_next + 1u) % 8u);
}

static void owe(uint8_t type, uint8_t id, const char *to, uint32_t at)
{
	k.ack_active = true;
	k.ack_type = type;
	k.ack_id = id;
	memcpy(k.ack_to, to, sizeof(k.ack_to));
	k.ack_at = at;
}

// Printable text from a packet into out (at most max characters)
static size_t clean(char *out, const uint8_t *s, size_t n, size_t max)
{
	size_t m = 0;
	for (size_t i = 0; i < n && m < max; i++)
		out[m++] = (s[i] >= 0x20u && s[i] < 0x7Fu) ? (char)s[i] : '?';
	out[m] = '\0';
	return m;
}

static void deliver(const char *from, const char *text, bool to_all, uint32_t now_ms)
{
	k.v.rx_msgs++;
	if (k.inbox != NULL)
		k.inbox(from, text, to_all, now_ms);
}

// A PATH packet: pass it on when we are the digipeater it names next, or take it when it is for us
static void path_in(const uint8_t *p, const char *to, const char *from, uint32_t now_ms)
{
	uint8_t id = p[3], len = p[18];
	const uint8_t *t = &p[19];
	char v[2][K5SMS_CALL_LEN + 1];
	if (len < K5SMS_PATH_HEAD || len > 51u || k.me[0] == '\0' || !k5sms_call(v[0], t))
		return;
	unsigned nv = k5sms_call(v[1], &t[7]) ? 2u : 1u;
	if (v[0][0] == '\0')
		return;
	if (nv == 2u && v[1][0] == '\0')
		nv = 1u;
	unsigned hop = t[14];
	if (hop > nv)
		return;
	const char *target = hop < nv ? v[hop] : to;		// who takes it now
	const char *sender = hop == 0u ? from : v[hop - 1u];	// who just sent it
	if (strcmp(target, k.me) != 0)
		return;
	bool last = hop == nv;
	if (!last && (k.opts & K5SMS_OPT_DIGI) == 0)
		return;		// not a digipeater: no answer, the sender gives up
	bool dup = seen_before(id, from);
	if (!last && !dup && k.out_active)
		return;		// busy with a packet of our own: no answer, the sender tries again
	owe(K5SMS_ACK, id, sender, now_ms + K5SMS_ACK_DELAY_MS);	// every hop is answered, a repeat too
	if (dup)
		return;
	remember(id, from);
	if (!last) {		// on to the next one, after our answer
		memcpy(k.out_text, t, len);
		k.out_text[14] = (char)(hop + 1u);
		k.out_len = len;
		k.out_type = K5SMS_PATH;
		k.out_id = id;
		memcpy(k.out_to, to, sizeof(k.out_to));
		memcpy(k.out_from, from, sizeof(k.out_from));
		memcpy(k.ack_from, hop + 1u < nv ? v[hop + 1u] : to, sizeof(k.ack_from));
		k.out_digi = true;
		k.out_active = true;
		k.wait_ack = false;
		k.out_tries = 0;
		k.next_ms = now_ms + 2u * K5SMS_ACK_DELAY_MS;
		return;
	}
	char text[K5SMS_TEXT_MAX + 1 + 2 * K5SMS_CALL_LEN + 4];
	int h = nv == 2u ? snprintf(text, sizeof text, "[%s,%s] ", v[0], v[1]) : snprintf(text, sizeof text, "[%s] ", v[0]);
	clean(&text[h], &t[K5SMS_PATH_HEAD], len - K5SMS_PATH_HEAD, K5SMS_TEXT_MAX);
	deliver(from, text, false, now_ms);
}

// A part of an Internet answer for us (NET, or NETB / NETBL in a burst): text[0] its index, text[1] the number of
// parts. Each new part goes to the inbox as "(i/n) text"
static void net_in(const uint8_t *p, const char *from, uint32_t now_ms)
{
	uint8_t type = p[2], id = p[3], len = p[18];
	const uint8_t *t = &p[19];
	if (type == K5SMS_NET)
		owe(K5SMS_ACK, id, from, now_ms + K5SMS_ACK_DELAY_MS);
	else	// one answer for a whole burst, after its last part (or a while after a part when the last is lost)
		owe(K5SMS_NETACK, id, from, now_ms + (type == K5SMS_NETBL ? K5SMS_ACK_DELAY_MS : 1500u));
	if (len < 2u || len > 51u || t[1] == 0u || t[0] >= t[1] || t[0] >= K5SMS_NET_PARTS)
		return;
	if (type == K5SMS_NET) {	// a repeat (our answer was lost) is only answered
		if (seen_before(id, from))
			return;
		remember(id, from);
	}
	uint8_t idx = t[0], count = t[1] > K5SMS_NET_PARTS ? (uint8_t)K5SMS_NET_PARTS : t[1];
	uint32_t all = (1u << count) - 1u;
	// a new answer: another gateway, another size, the last one complete (and not a part of its burst again), or its
	// first part again
	if (strcmp(from, k.net_from) != 0 || count != k.net_count || (k.net_got == all && id != k.net_id) ||
	    (idx == 0u && (k.net_got & 1u) != 0u && id != k.net_id)) {
		memcpy(k.net_from, from, sizeof(k.net_from));
		k.net_count = count;
		k.net_got = 0;
	}
	k.net_id = id;
	if (k.net_got & (1u << idx))
		return;		// had it
	k.net_got |= 1u << idx;
	char text[K5SMS_TEXT_MAX + 12];
	int h = snprintf(text, sizeof text, "(%u/%u) ", (unsigned)idx + 1u, (unsigned)count);
	clean(&text[h], &t[2], len - 2u, K5SMS_TEXT_MAX);
	deliver(from, text, false, now_ms);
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
		if (for_me && k.out_active && k.wait_ack && id == k.out_id && strcmp(from, k.ack_from) == 0) {
			if (k.sent_fsk)
				k.fsk_sure = true;	// heard: keep this polarity
			finish(type == K5SMS_NAK ? K5SMS_FAILED : K5SMS_DELIVERED);
		}
		return;
	}
	if (type == K5SMS_PATH) {
		path_in(p, to, from, now_ms);
		return;
	}
	if (type == K5SMS_NET || type == K5SMS_NETB || type == K5SMS_NETBL) {
		if (for_me)
			net_in(p, from, now_ms);
		return;
	}
	if (type != K5SMS_MSG || p[18] > K5SMS_TEXT_MAX)
		return;
	if (for_me)		// answered again for a repeat: our first answer may have been lost
		owe(K5SMS_ACK, id, from, now_ms + K5SMS_ACK_DELAY_MS);
	bool others = !for_me && !to_all;
	if (others && (k.opts & K5SMS_OPT_OTHERS) == 0)
		return;
	if (seen_before(id, from))
		return;
	remember(id, from);
	char text[K5SMS_TEXT_MAX + K5SMS_CALL_LEN + 4];
	size_t h = 0;
	if (others) {		// for someone else: ">DL1ABC text"
		h = (size_t)snprintf(text, sizeof text, ">%s ", to);
	}
	clean(&text[h], &p[19], p[18], K5SMS_TEXT_MAX);
	char orig[K5SMS_CALL_LEN + 1];
	size_t n = for_me && text[0] == '<' ? take_call(orig, &text[1], " ") : 0u;
	if (n >= 3u && text[1 + n] == ' ' && call_ok(orig, 3)) {
		// came through a relay ("<WRITER text"): the writer is the sender, the relay goes in front
		char body[sizeof text + K5SMS_CALL_LEN + 3];
		snprintf(body, sizeof body, "[%s] %s", from, &text[2 + n]);
		deliver(orig, body, false, now_ms);
		return;
	}
	deliver(from, text, to_all, now_ms);
}

bool k5sms_repair(const uint8_t *nib, size_t n, uint8_t *pkt)
{
	uint8_t t[K5SMS_DIGITS_MAX + 1u];
	if (n + 1u > sizeof t || n < 11u)
		return false;
	if ((n & 1u) != 0) {
		// A digit lost (two tones too short or too weak): put each value at each place
		for (size_t at = 0; at <= n; at++) {
			memcpy(t, nib, at);
			memcpy(&t[at + 1u], &nib[at], n - at);
			for (uint8_t v = 0; v < 16u; v++) {
				t[at] = v;
				if (k5sms_unpack(t, n + 1u, pkt))
					return true;
			}
		}
		// A digit counted twice (a tone broken by a fade): leave each one out
		for (size_t at = 0; at < n; at++) {
			memcpy(t, nib, at);
			memcpy(&t[at], &nib[at + 1u], n - at - 1u);
			if (k5sms_unpack(t, n - 1u, pkt))
				return true;
		}
		return false;
	}
	// One digit heard wrong: each other value at each place
	memcpy(t, nib, n);
	for (size_t at = 0; at < n; at++) {
		for (uint8_t v = 1; v < 16u; v++) {
			t[at] = (uint8_t)((nib[at] + v) & 15u);
			if (k5sms_unpack(t, n, pkt))
				return true;
		}
		t[at] = nib[at];
	}
	return false;
}

static void end_packet(uint32_t now_ms)
{
	if (k.nn == 0)
		return;
	uint8_t p[K5SMS_PACKET];
	k.v.rx_packets++;
	if (k5sms_unpack(k.nib, k.nn, p)) {
		packet_in(p, now_ms);
	} else if (k5sms_repair(k.nib, k.nn, p)) {
		k.v.rx_fixed++;
		packet_in(p, now_ms);
	} else {
		k.v.rx_bad++;
	}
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

// A frame from the FSK receiver: a packet when the magic and CRC agree. The byte and bit order it came in is the one
// the sender's chip uses, so ours follows it (the polarity of what we hear says nothing about how we deviate)
static bool on_fsk(const uint8_t *p, uint8_t variant, void *ctx)
{
	uint32_t now_ms = *(const uint32_t *)ctx;
	uint16_t crc = (uint16_t)(p[70] | p[71] << 8);
	if (p[0] != (K5SMS_MAGIC & 0xFFu) || p[1] != (K5SMS_MAGIC >> 8) || k5sms_crc(p, K5SMS_DATA) != crc)
		return false;	// a false sync in noise, or a lane that sampled badly: another lane may have it
	k.v.rx_fsk++;
	uint8_t order = (uint8_t)(variant & (K5FSK_V_LOWFIRST | K5FSK_V_LSBFIRST));
	if (order != k.fsk_order)
		k.fsk_sure = false;	// a polarity found with another order means nothing now
	k.fsk_order = order;
	k.fsk_heard = true;
	k.v.fsk_variant = variant;
	k.v.rx_packets++;
	packet_in(p, now_ms);
	return true;
}

void k5sms_rx_start(uint32_t rate_hz)
{
	k5sms_dtmf_init(&k.dtmf, rate_hz);
	k5fsk_rx_init(&k.fsk, rate_hz);
	k.nn = 0;
	k.rx_on = true;
}

void k5sms_rx_audio(const int16_t *s, size_t n, uint32_t now_ms)
{
	if (!k.rx_on)
		return;
	k5sms_dtmf_feed(&k.dtmf, s, n, on_digit, NULL);
	k5fsk_rx_feed(&k.fsk, s, n, on_fsk, &now_ms);
	if (k.nn != 0 && k5fsk_rx_busy(&k.fsk))
		k5fsk_rx_init(&k.fsk, k.dtmf.rate);	// DTMF digits are coming in: what the FSK receiver found is a false sync
	if (!k5fsk_rx_busy(&k.fsk)) {
		k.fsk_hold = false;
	} else if (!k.fsk_hold) {	// a frame is never longer than this, also when the audio stops coming
		k.fsk_hold = true;
		k.fsk_until = now_ms + K5SMS_FSK_HOLD_MS;
	}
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
	if (k.me[0] == '\0' || k.sending != 0 || k.nn != 0 || (k.rx_on && k.fsk_hold && (int32_t)(now_ms - k.fsk_until) < 0))
		return false;	// no callsign, or a packet is coming in
	return (k.ack_active && (int32_t)(now_ms - k.ack_at) >= 0) ||
	       (k.out_active && !k.wait_ack && (int32_t)(now_ms - k.next_ms) >= 0);
}

// The packet that goes out now into p
static bool take_packet(uint8_t *p, uint32_t now_ms)
{
	if (!k5sms_tx_pending(now_ms))
		return false;
	if (k.ack_active && (int32_t)(now_ms - k.ack_at) >= 0) {
		uint8_t mask[4] = { (uint8_t)k.net_got, (uint8_t)(k.net_got >> 8), (uint8_t)(k.net_got >> 16),
				    (uint8_t)(k.net_got >> 24) };
		bool netack = k.ack_type == K5SMS_NETACK;
		k5sms_build(p, k.ack_type, k.ack_id, k.ack_to, k.me, netack ? (const char *)mask : NULL, netack ? 4u : 0u);
		k.ack_active = false;
		k.sending = 2;
	} else {
		k5sms_build(p, k.out_type, k.out_id, k.out_to, k.out_from[0] != '\0' ? k.out_from : k.me, k.out_text,
			    k.out_len);
		k.sending = 1;
	}
	return true;
}

size_t k5sms_tx_take(char *out, uint32_t now_ms)
{
	uint8_t p[K5SMS_PACKET];
	if (!take_packet(p, now_ms))
		return 0;
	if (k.sending == 1)
		k.sent_fsk = false;
	return k5sms_digits(p, out);
}

bool k5sms_fsk(void)
{
	return (k.opts & K5SMS_OPT_DTMF) == 0;
}

uint8_t k5sms_fsk_variant(void)
{
	if (k.test_variant <= (K5FSK_V_LOWFIRST | K5FSK_V_LSBFIRST | K5FSK_V_INVERT))
		return k.test_variant;
	return (uint8_t)(k.fsk_order | (k.fsk_flip ? K5FSK_V_INVERT : 0u));
}

size_t k5sms_tx_take_fsk(uint8_t *frame, uint32_t now_ms)
{
	uint8_t p[K5SMS_PACKET];
	if (!take_packet(p, now_ms))
		return 0;
	if (k.sending == 1)
		k.sent_fsk = true;
	k5fsk_frame(p, k5sms_fsk_variant(), frame);
	return K5FSK_CHIPS;
}

void k5sms_tx_done(bool sent, uint32_t now_ms)
{
	if (k.sending == 1) {
		if (sent) {
			k.out_tries++;
			k.v.tx_packets++;
			if (!k.out_digi)
				k.v.tries = k.out_tries;
			if (strcmp(k.out_to, "ALL") == 0 && k.out_type == K5SMS_MSG) {	// nobody answers a message to everyone
				finish(K5SMS_DELIVERED);
			} else {
				k.wait_ack = true;
				k.sent_ms = now_ms;
				if (!k.out_digi)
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
