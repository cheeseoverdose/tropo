// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Kerchunk Deck Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The Tropo link's shared level (core/klink, docs/spec/tropo-link.md): Reed-Solomon, the speed header and the
// blocks, then APRS frames both ways through radio models.
//  In: a radio with an FSK chip sends a burst (Gaussian FSK, BT 0.5, +-4 kHz, a frequency offset) into an FM
//    receiver's audio (optional de-emphasis, 300 Hz - 3 kHz, hum at 350 Hz, noise), 8 kHz PCM into klink's receive.
//  Out: klink's PCM through an FM transmitter's audio (pre-emphasis about 4 dB from 1.2 to 2.2 kHz, a limiter at
//    5.2 kHz, a 3 kHz splatter filter) into an FSK chip's receiver: bit timing, hard decisions, the sync matched
//    exactly, Manchester and Reed-Solomon in software, as the chip's radio does it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "klink/klink.h"
#include "klink/tl_frame.h"
#include "klink/tl_rs.h"
#include "klink/tl_smodem.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// The RTOS heap (FreeRTOS.h's stand-in): counted, and refused when a test says so
static int heap_allocs, heap_frees, heap_refuse;
void *pvPortMalloc(size_t n)
{
	if (heap_refuse) {
		return NULL;
	}
	heap_allocs++;
	return malloc(n);
}
void vPortFree(void *p)
{
	heap_frees++;
	free(p);
}

#define FS_HI 48000
#define UP (FS_HI / TL_SMOD_RATE)

static unsigned long long rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return (uint32_t)(rng >> 32);
}
static double gauss(void)
{
	double u1 = (rnd() + 1.0) / 4294967297.0, u2 = rnd() / 4294967296.0;
	return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}

typedef struct { double b0, b1, b2, a1, a2, x1, x2, y1, y2; } bq_t;
static void bq_lp(bq_t *f, double fc, double fs, double q)
{
	double K = tan(M_PI * fc / fs), n = 1 / (1 + K / q + K * K);
	f->b0 = K * K * n; f->b1 = 2 * f->b0; f->b2 = f->b0;
	f->a1 = 2 * (K * K - 1) * n; f->a2 = (1 - K / q + K * K) * n;
	f->x1 = f->x2 = f->y1 = f->y2 = 0;
}
static void bq_hp(bq_t *f, double fc, double fs, double q)
{
	double K = tan(M_PI * fc / fs), n = 1 / (1 + K / q + K * K);
	f->b0 = n; f->b1 = -2 * n; f->b2 = n;
	f->a1 = 2 * (K * K - 1) * n; f->a2 = (1 - K / q + K * K) * n;
	f->x1 = f->x2 = f->y1 = f->y2 = 0;
}
static double bq(bq_t *f, double x)
{
	double y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
	f->x2 = f->x1; f->x1 = x; f->y2 = f->y1; f->y1 = y;
	return y;
}

// ---- Reed-Solomon, the header and blocks --------------------------------------------------------------------------
static void test_rs(void)
{
	int bad = 0, cases = 0, detected = 0, miscorrected = 0;
	for (int t = 0; t < 600; t++) {
		uint8_t cw[127], orig[127];
		for (int i = 0; i < 111; i++) {
			cw[i] = (uint8_t)rnd();
		}
		tl_rs_encode(cw, 111, cw + 111, 16);
		memcpy(orig, cw, sizeof cw);
		int e = (int)(rnd() % 9), f = (int)(rnd() % (17 - 2 * e)), beyond = t % 6 == 5;
		if (beyond) {
			e = 9 + (int)(rnd() % 6);	// past 8 errors: must not come back as a wrong codeword often
			f = 0;
		}
		uint16_t eras[16];
		bool used[127] = { false };
		for (int i = 0; i < e + f; i++) {
			int p;
			do {
				p = (int)(rnd() % 127);
			} while (used[p]);
			used[p] = true;
			cw[p] ^= (uint8_t)(1 + rnd() % 255);
			if (i >= e) {
				eras[i - e] = (uint16_t)p;
			}
		}
		int r = tl_rs_decode(cw, 127, 16, eras, (unsigned)f);
		if (beyond) {
			detected += r < 0;
			miscorrected += r >= 0 && memcmp(cw, orig, sizeof cw) != 0;
		} else {
			cases++;
			bad += r < 0 || memcmp(cw, orig, sizeof cw) != 0;
		}
	}
	printf("# Reed-Solomon: %d of %d correctable cases failed; beyond capacity %d detected, %d miscorrected\n", bad,
	       cases, detected, miscorrected);
	CHECK(bad == 0);
	CHECK(miscorrected <= 2);
}

static void test_frames(void)
{
	tl_hdr_t h = { .kind = TL_K_UI, .level = TL_L_SHARED, .top = TL_L_FSK15K, .nblk = 3, .blen = 97, .burst = 200 };
	strcpy(h.src, "ZL0TDK-7");
	strcpy(h.dst, TL_CALL_ALL);
	uint8_t b[TL_HDR_LEN], bad[TL_HDR_LEN] = { 0 };
	tl_hdr_encode(&h, b);
	b[3] ^= 0x55;	// 3 errors and 4 erasures: within the 8 parity bytes
	b[9] ^= 0x01;
	b[17] ^= 0xFF;
	bad[0] = bad[5] = bad[20] = bad[22] = 1;
	tl_hdr_t g;
	CHECK(tl_hdr_decode(b, bad, &g));
	CHECK(g.kind == TL_K_UI && strcmp(g.src, "ZL0TDK-7") == 0 && strcmp(g.dst, TL_CALL_ALL) == 0);
	CHECK(g.level == TL_L_SHARED && g.top == TL_L_FSK15K && g.nblk == 3 && g.blen == 97 && g.burst == 200);
	uint8_t data[70], blk[97], badb[97] = { 0 };
	for (unsigned i = 0; i < sizeof data; i++) {
		data[i] = (uint8_t)(i * 7 + 1);
	}
	tl_blk_t k = { 2, 8, 33, TL_PT_AX25, 0, 140, 210, data, 70 };
	tl_blk_encode(&k, TL_L_SHARED, 97, blk);
	blk[10] ^= 0x10;
	badb[50] = 1;
	tl_blk_t o;
	CHECK(tl_blk_decode(blk, TL_L_SHARED, 97, badb, &o));
	CHECK(o.idx == 2 && o.burst4 == 8 && o.msg == 33 && o.ptype == TL_PT_AX25 && o.offset == 140 && o.total == 210);
	CHECK(o.dlen == 70 && memcmp(o.data, data, 70) == 0);
	CHECK(tl_blk_cap(TL_L_SHARED, 127) == 100);
}

// ---- The frames ---------------------------------------------------------------------------------------------------
// An APRS frame as AX.25 without its FCS: destination, source, control 0x03, PID 0xF0, the information field
static size_t ax25(uint8_t *out, const char *dst, const char *src, uint8_t ssid, const char *info)
{
	size_t n = 0;
	const char *calls[2] = { dst, src };
	for (int a = 0; a < 2; a++) {
		for (size_t i = 0; i < 6; i++) {
			out[n++] = (uint8_t)((i < strlen(calls[a]) ? calls[a][i] : ' ') << 1);
		}
		out[n++] = (uint8_t)(0x60 | ((a ? ssid : 0) << 1) | (a ? 1 : 0));
	}
	out[n++] = 0x03;
	out[n++] = 0xF0;
	memcpy(out + n, info, strlen(info));
	return n + strlen(info);
}

static uint8_t got[4][KLINK_FRAME_MAX];
static size_t got_n[4];
static int ngot;
static void on_frame(const uint8_t *f, size_t n, void *ctx)
{
	(void)ctx;
	if (ngot < 4) {
		memcpy(got[ngot], f, n);
		got_n[ngot++] = n;
	}
}

// ---- In: an FSK chip radio's burst through an FM receiver into klink --------------------------------------------
static int8_t chips[60000];
static int nchips;
static void put_chip(int v) { if (nchips < (int)sizeof chips) chips[nchips++] = (int8_t)v; }
static void put_word(uint32_t w) { for (int i = 31; i >= 0; i--) put_chip(((w >> i) & 1) ? 1 : -1); }
static void put_bytes(const uint8_t *b, unsigned n)
{
	uint8_t ch[2];
	for (unsigned i = 0; i < n; i++) {
		tl_man_encode(&b[i], 1, ch);
		for (int j = 0; j < 16; j++) {
			put_chip(((ch[j / 8] >> (7 - j % 8)) & 1) ? 1 : -1);
		}
	}
}

// A burst as the FSK chip radio sends it: its 96-chip preamble, the header, the blocks (each its own preamble and sync).
// Its top level is its own fastest: the shared level is what it sends us
static void chip_burst(uint8_t kind, uint8_t level, const uint8_t *frame, size_t n)
{
	nchips = 0;
	unsigned over = TL_BLK_HEAD + 2u + TL_BLK_PAR, blen = n + over < 127 ? (unsigned)n + over : 127, cap = blen - over;
	unsigned nblk = ((unsigned)n + cap - 1) / cap;
	tl_hdr_t h = { .kind = kind, .level = level, .top = TL_L_FSK15K, .nblk = (uint8_t)nblk, .blen = (uint8_t)blen,
		       .burst = 9 };
	strcpy(h.src, "ZL0TDK-7");
	strcpy(h.dst, TL_CALL_ALL);
	uint8_t hb[TL_HDR_LEN];
	tl_hdr_encode(&h, hb);
	for (int i = 0; i < TL_HDR_PREAMBLE; i++) put_chip((i & 1) ? -1 : 1);
	put_word(tl_man_word16(TL_SYNC_HDR_WORD));
	put_bytes(hb, TL_HDR_LEN);
	for (unsigned b = 0; b < nblk; b++) {
		uint8_t blk[127];
		uint32_t off = b * cap, dl = (uint32_t)n - off < cap ? (uint32_t)n - off : cap;
		tl_blk_t k = { (uint8_t)b, 9, 77, TL_PT_AX25, 0, off, (uint32_t)n, frame + off, (uint16_t)dl };
		tl_blk_encode(&k, TL_L_SHARED, (uint8_t)blen, blk);
		for (int i = 0; i < TL_MANCH_GAP_CHIPS; i++) put_chip((i & 1) ? -1 : 1);
		put_word(tl_man_word16(TL_SYNC_BLK_WORD));
		put_bytes(blk, blen);
	}
}

// The chips through the FM receiver's audio into klink: frames heard
static int hear(double snr_db, double offset_hz, double hum, bool deemph)
{
	int nhi = nchips * (FS_HI / 2000) + FS_HI / 5;
	double *f = calloc((size_t)nhi, sizeof(double));
	double sig = 0.1325e-3 * FS_HI;	// Gaussian, BT 0.5 at 2000 chips a second
	int kl = (int)(4 * sig), spc = FS_HI / 2000;
	double k[64], ks = 0;
	for (int i = -kl; i <= kl; i++) ks += k[i + kl] = exp(-0.5 * (i / sig) * (i / sig));
	for (int n = 0; n < nhi; n++) {
		double acc = 0;
		for (int i = -kl; i <= kl; i++) {
			int m = n + i - FS_HI / 20, ci = m / spc;	// 50 ms of carrier first
			acc += (m >= 0 && ci < nchips ? chips[ci] : 0) * k[i + kl];
		}
		f[n] = 4000.0 * acc / ks + offset_hz;
	}
	bq_t hp, lp1, lp2;
	bq_hp(&hp, 300, FS_HI, 0.707);
	bq_lp(&lp1, 3000, FS_HI, 0.541);
	bq_lp(&lp2, 3000, FS_HI, 1.307);
	double de = 0, a_de = 1 - exp(-2 * M_PI * 300.0 / FS_HI), nsd = 4000.0 / pow(10, snr_db / 20);
	int n8 = nhi / UP;
	int16_t *pcm = calloc((size_t)n8, sizeof(int16_t));
	for (int n = 0; n < nhi; n++) {
		double x = f[n] + nsd * gauss() * sqrt((double)UP);
		if (deemph) {
			de += a_de * (x - de);
			x = de * 3.3;
		}
		x = bq(&lp2, bq(&lp1, bq(&hp, x))) + hum * 4000.0 * sin(2 * M_PI * 350.0 * n / FS_HI);
		if (n % UP == 0) {
			double v = x * 2.0;	// 4 kHz: PCM 8000
			pcm[n / UP] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	}
	ngot = 0;
	CHECK(klink_rx_start(on_frame, NULL));
	for (int i = 0; i < n8; i += 160) {
		klink_rx_audio(pcm + i, (size_t)(n8 - i < 160 ? n8 - i : 160));
	}
	klink_rx_stop();
	free(f);
	free(pcm);
	return ngot;
}

static void test_in(void)
{
	uint8_t fr[KLINK_FRAME_MAX];
	size_t n = ax25(fr, "APZTDK", "ZL0TDK", 7, ":Q1TST-7  :Tea on at the hut{12");
	chip_burst(TL_K_UI, TL_L_SHARED, fr, n);
	CHECK(hear(30, 0, 0, false) == 1 && got_n[0] == n && memcmp(got[0], fr, n) == 0);
	static const struct { double snr, off, hum; bool de; int min_ok; } c[] = {
		{ 20, 500, 0.3, false, 19 }, { 15, 800, 0.3, false, 17 }, { 25, 300, 0.9, false, 17 },
		{ 20, 500, 0.3, true, 19 },
	};
	for (unsigned t = 0; t < sizeof c / sizeof c[0]; t++) {
		int ok = 0;
		for (int k = 0; k < 20; k++) {
			ok += hear(c[t].snr, c[t].off, c[t].hum, c[t].de) == 1 && got_n[0] == n && memcmp(got[0], fr, n) == 0;
		}
		printf("# in: SNR %2.0f dB, offset %3.0f Hz, hum %.1f, %s: %2d/20\n", c[t].snr, c[t].off, c[t].hum,
		       c[t].de ? "de-emphasized" : "flat audio", ok);
		CHECK(ok >= c[t].min_ok);
	}
	// A long frame: three blocks, put together
	char info[251];
	memset(info, 0, sizeof info);
	for (int i = 0; i < 250; i++) info[i] = (char)('A' + i % 26);
	info[0] = '>';
	n = ax25(fr, "APZTDK", "ZL0TDK", 7, info);
	chip_burst(TL_K_UI, TL_L_SHARED, fr, n);
	CHECK(hear(25, 200, 0.2, false) == 1 && got_n[0] == n && memcmp(got[0], fr, n) == 0);
	// Not for APRS: an ACK, a burst on another level (an FM receiver can't hear it), DATA between two others
	chip_burst(TL_K_ACK, TL_L_SHARED, fr, 60);
	CHECK(hear(30, 0, 0, false) == 0);
	chip_burst(TL_K_UI, TL_L_LORA7, fr, 60);
	CHECK(hear(30, 0, 0, false) == 0);
	chip_burst(TL_K_DATA, TL_L_SHARED, fr, 60);
	CHECK(hear(30, 0, 0, false) == 0);
	klink_stats_t st;
	klink_stats(&st);
	CHECK(st.headers > 0 && st.frames > 0);
}

// ---- Out: klink's PCM through an FM transmitter into an FSK chip's receiver ---------------------------------------
typedef struct {
	int headers;
	tl_hdr_t h;
	uint8_t frame[KLINK_FRAME_MAX];
	uint32_t have, total;
	int chip_err, nchip;
} heard_t;

static int16_t txpcm[100000];
static int ntxpcm;

static void send(const uint8_t *frame, size_t n, int16_t amp)
{
	CHECK(klink_tx_begin("Q1TST-7", frame, n, 300, 12345) == KLINK_TX_OK);
	ntxpcm = 0;
	size_t k;
	while ((k = klink_tx_fill(NULL, txpcm + ntxpcm, 64, amp)) > 0 && ntxpcm < 99000) {	// as an interrupt asks
		ntxpcm += (int)k;
		if (k < 64) {
			break;
		}
	}
	klink_tx_end();
}

static heard_t chip_receiver(double snr_db, double offset_hz, bool tx_preemph)
{
	int nhi = ntxpcm * UP;
	double *f = calloc((size_t)nhi, sizeof(double)), prev = 0;
	bq_t lp1, lp2, rl1, rl2;
	bq_lp(&lp1, 3000, FS_HI, 0.541);
	bq_lp(&lp2, 3000, FS_HI, 1.307);
	for (int n = 0; n < nhi; n++) {
		double x = txpcm[n / UP] * (4000.0 / 560.0);	// PCM 560: 4 kHz
		if (tx_preemph && n % UP == 0) {	// about +4 dB from 1.2 to 2.2 kHz
			double y = x + 1.8 * (x - prev);
			prev = x;
			x = y;
		}
		x = x > 5200 ? 5200 : x < -5200 ? -5200 : x;
		f[n] = bq(&lp2, bq(&lp1, x)) + offset_hz;
	}
	bq_lp(&rl1, 1500, FS_HI, 0.541);
	bq_lp(&rl2, 1500, FS_HI, 1.307);
	double nsd = 4000.0 / pow(10, snr_db / 20), ph = 0, acc = 0, pv = 0;
	int spb = FS_HI / 2000, nb = 0;
	static uint8_t bits[100000];
	for (int n = 0; n < nhi; n++) {
		double x = bq(&rl2, bq(&rl1, f[n] + nsd * gauss() * sqrt((double)UP)));
		if ((x >= 0) != (pv >= 0)) {
			ph += ph < spb / 2.0 ? -ph / 8 : (spb - ph) / 8;	// bit timing from the crossings
		}
		pv = x;
		acc += x;
		ph += 1;
		if (ph >= spb) {
			ph -= spb;
			if (nb < (int)sizeof bits) bits[nb++] = acc > 0;
			acc = 0;
		}
	}
	heard_t r;
	memset(&r, 0, sizeof r);
	uint32_t hs = tl_man_word16(TL_SYNC_HDR_WORD), bs = tl_man_word16(TL_SYNC_BLK_WORD), sh = 0;
	int expect = 0;
	for (int i = 0; i < nb; i++) {
		sh = sh << 1 | bits[i];
		bool hsync = sh == hs, bsync = expect > 0 && sh == bs;
		if (!hsync && !bsync) {
			continue;
		}
		int len = hsync ? TL_HDR_LEN : r.h.blen;
		if (i + 1 + 16 * len > nb) {
			break;
		}
		uint8_t cb[254], data[127], bad[127];
		memset(cb, 0, sizeof cb);
		for (int j = 0; j < 16 * len; j++) {
			cb[j / 8] |= (uint8_t)(bits[i + 1 + j] << (7 - j % 8));
		}
		tl_man_decode(cb, (size_t)len, data, bad);
		if (hsync) {
			uint8_t clean[TL_HDR_LEN], ch[2 * TL_HDR_LEN];
			if (tl_hdr_decode(data, bad, &r.h)) {
				r.headers++;
				expect = r.h.nblk;
				tl_hdr_encode(&r.h, clean);	// the chips it should have heard, to count its errors
				tl_man_encode(clean, TL_HDR_LEN, ch);
				for (int j = 0; j < 16 * TL_HDR_LEN; j++) {
					r.nchip++;
					r.chip_err += bits[i + 1 + j] != ((ch[j / 8] >> (7 - j % 8)) & 1);
				}
			}
		} else {
			tl_blk_t b;
			if (tl_blk_decode(data, TL_L_SHARED, r.h.blen, bad, &b) && b.offset + b.dlen <= sizeof r.frame) {
				memcpy(r.frame + b.offset, b.data, b.dlen);
				r.have += b.dlen;
				r.total = b.total;
			}
			expect--;
		}
		i += 16 * len;
		sh = 0;
	}
	free(f);
	return r;
}

static void test_out(void)
{
	uint8_t fr[KLINK_FRAME_MAX];
	size_t n = ax25(fr, "APRDF0", "Q1TST", 7, "!4903.50N/07201.75W[On the tops");
	send(fr, n, 558);	// level 62 on a board whose level 50 is PCM 450
	// the lead-in (300 ms), the header, one block of n + 27 bytes, 5 ms of tail
	CHECK(ntxpcm == (int)((600 + 32 + 16 * TL_HDR_LEN + TL_MANCH_GAP_CHIPS + 32 + 16 * (n + 27)) * 4 + 40));
	heard_t r = chip_receiver(30, 0, false);
	CHECK(r.headers == 1 && r.h.kind == TL_K_UI && strcmp(r.h.src, "Q1TST-7") == 0 && r.h.level == TL_L_SHARED);
	CHECK(r.h.top == TL_L_SHARED && r.h.nblk == 1 && strcmp(r.h.dst, TL_CALL_ALL) == 0);
	CHECK(r.total == n && r.have == n && memcmp(r.frame, fr, n) == 0);
	static const struct { double snr, off; bool pre; int min_ok; } c[] = {
		{ 20, 500, false, 19 }, { 20, 500, true, 19 }, { 14, 300, false, 15 },
	};
	for (unsigned t = 0; t < sizeof c / sizeof c[0]; t++) {
		int ok = 0, ce = 0, cn = 0;
		for (int k = 0; k < 20; k++) {
			heard_t h = chip_receiver(c[t].snr, c[t].off, c[t].pre);
			ok += h.headers == 1 && h.have == n && memcmp(h.frame, fr, n) == 0;
			ce += h.chip_err;
			cn += h.nchip;
		}
		printf("# out: SNR %2.0f dB, offset %3.0f Hz, %s: %2d/20, header chip errors %.2f%%\n", c[t].snr, c[t].off,
		       c[t].pre ? "pre-emphasis" : "flat TX", ok, cn ? 100.0 * ce / cn : 100.0);
		CHECK(ok >= c[t].min_ok);
	}
	// A long one: three blocks
	char info[251];
	memset(info, 0, sizeof info);
	for (int i = 0; i < 250; i++) info[i] = (char)('a' + i % 26);
	info[0] = '>';
	n = ax25(fr, "APRDF0", "Q1TST", 7, info);
	send(fr, n, 558);
	r = chip_receiver(25, 0, false);
	CHECK(r.headers == 1 && r.h.nblk == 3 && r.h.blen == 127 && r.have == n && memcmp(r.frame, fr, n) == 0);
	// Each burst numbers its message anew: the next one's header differs
	uint8_t burst = r.h.burst;
	send(fr, n, 558);
	r = chip_receiver(30, 0, false);
	CHECK(r.headers == 1 && r.h.burst == (uint8_t)(burst + 1));
	// Round trip: klink's transmit into klink's receive, PCM to PCM
	send(fr, n, 4000);
	ngot = 0;
	CHECK(klink_rx_start(on_frame, NULL));
	klink_rx_audio(txpcm, (size_t)ntxpcm);
	klink_rx_stop();
	CHECK(ngot == 1 && got_n[0] == n && memcmp(got[0], fr, n) == 0);
}

static void test_refusals(void)
{
	uint8_t fr[KLINK_FRAME_MAX + 1];
	memset(fr, 'x', sizeof fr);
	CHECK(klink_tx_begin("Q1TST-7", fr, KLINK_FRAME_MAX + 1, 300, 1) == KLINK_TX_REFUSED);	// too long
	CHECK(klink_tx_begin("Q1TST-77", fr, 40, 300, 1) == KLINK_TX_REFUSED);	// no such SSID
	CHECK(klink_tx_begin("Q1TST-7", fr, 0, 300, 1) == KLINK_TX_REFUSED);
	heap_refuse = 1;
	CHECK(klink_tx_begin("Q1TST-7", fr, 40, 300, 1) == KLINK_TX_NO_MEMORY);
	CHECK(!klink_rx_start(on_frame, NULL) && !klink_rx_running());
	heap_refuse = 0;
	CHECK(klink_tx_fill(NULL, (int16_t[8]){ 0 }, 8, 500) == 0 && klink_tx_ms() == 0);	// nothing to send
	CHECK(klink_tx_begin("Q1TST-7", fr, KLINK_FRAME_MAX, 1000, 1) == KLINK_TX_OK);	// the longest, after 1 s
	CHECK(klink_tx_ms() > 5000 && klink_tx_ms() < 5600);	// under the radio core's 6 s for a transmission
	klink_tx_end();
	CHECK(klink_level(50) == 62 && klink_level(90) == 100);
	CHECK(heap_allocs == heap_frees);	// every burst's and listen's memory given back
}

int main(void)
{
	test_rs();
	test_frames();
	test_in();
	test_out();
	test_refusals();
	printf("# klinkTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
