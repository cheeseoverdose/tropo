// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Slow-scan television receive (sstv.h, docs/spec/sstv.md).
//
// Frequencies are carried as "angle units": the phase step from one 8 kHz sample to the next of a tone, in 65536ths of
// a turn, less the step of the 1700 Hz the mixer takes off. 1 Hz is 8.192 units; 1200 Hz (sync) is -4096, 1500 Hz
// (black) -1638, 2300 Hz (white) 4915.
#include "sstv/sstv.h"
#include <string.h>

#define A(hz)		((int32_t)(((int32_t)(hz) - 1700) * 8192 / 1000))
#define A_BLACK		A(1500)
#define A_WHITE		A(2300)
#define A_SYNC_EDGE	A(1350)		// between sync (1200) and black (1500): a sync is under it
#define A_LEAD_LO	A(1800)		// the leader is 1900 Hz
#define A_LEAD_HI	A(2000)
#define A_START		A(1400)		// the start bit's 1200 Hz is under it, the leader's 1900 over it
#define A_LOW		A(1000)		// under any tone of the header: noise
#define A_BIT		A(1200)		// a data bit: 1100 Hz (1) under it, 1300 Hz (0) over it

#define VIS_BIT		240u		// samples a header bit (30 ms)
#define VIS_LEADER	1200u		// samples of leader (150 ms) before a start bit is looked for
#define VIS_GAP		160u		// samples off the leader (20 ms) it survives: the 10 ms break between its halves
// The smoothed frequency crosses A_START this many samples after the start bit began in the filtered stream that
// pixels are read from (measured on the synthesized header, tests/host/sstvTest.c)
#define VIS_LAG		5u
// ... and A_SYNC_EDGE this long (1/256 samples) after the sync's end (the same test)
#define SYNC_LAG_Q8	(3 * 256)
#define SYNC_TOL_US	20000u		// a sync this far from where it should be is noise, not the picture's
// A period whose frequency jumps more than this from sample to sample on average is noise: a picture, even at 0 dB
// SNR, stays under about 1600, noise through the low pass is near 4000 (tests/host/sstvTest.c). Squelch noise
// forms sync-like dips often enough that the syncs alone don't tell a picture that has stopped
#define JITTER_NOISE	2400u

// The low pass after the mixer: 21 taps, 1 kHz, Hamming, unity at 0 Hz (Q15). Each side band of the SSTV band
// (+-600 Hz around 1700) passes within 0.7 dB; the mixer's image (-2800 Hz and below) is 52 dB down
static const int16_t fir[SSTV_TAPS] = {
	83, 84, 0, -283, -689, -793, 0, 1984, 4738, 7180, 8159, 7180, 4738, 1984, 0, -793, -689, -283, 0, 84, 83,
};

// sin of m 80ths of a turn (Q15): 1700 Hz is 17 / 80 of a turn a sample at 8 kHz
#define OSC_N		80u
#define OSC_STEP	17u
static const int16_t sin80[OSC_N] = {
	0, 2571, 5126, 7649, 10126, 12539, 14876, 17121, 19260, 21280, 23170, 24916, 26509, 27938, 29196, 30273, 31163,
	31862, 32364, 32666, 32767, 32666, 32364, 31862, 31163, 30273, 29196, 27938, 26509, 24916, 23170, 21280, 19260,
	17121, 14876, 12539, 10126, 7649, 5126, 2571, 0, -2571, -5126, -7649, -10126, -12539, -14876, -17121, -19260,
	-21280, -23170, -24916, -26509, -27938, -29196, -30273, -31163, -31862, -32364, -32666, -32767, -32666, -32364,
	-31862, -31163, -30273, -29196, -27938, -26509, -24916, -23170, -21280, -19260, -17121, -14876, -12539, -10126,
	-7649, -5126, -2571,
};

// Each mode's scans as the public mode specifications give them (docs/spec/sstv.md 2). Only the scans that carry
// luminance or a color are listed; the porches, separators and the YUV modes' color difference scans are timed by
// the period alone. Scottie's period starts at the separator before green: its sync is in the middle of the line,
// before red, and its picture starts with a sync of its own (first_us) after the header
#define Y_SCAN(s, l, ln)	{ (s), (l), SSTV_SCAN_Y, (ln), true }
#define RGB(g, b, r, l)		{ { (g), (l), SSTV_SCAN_G, 0, false }, { (b), (l), SSTV_SCAN_B, 0, false }, \
				  { (r), (l), SSTV_SCAN_R, 0, true } }
#define PD(n, vis, w, ln, s)	{ n, vis, w, ln, 2, 22080u + 4u * (s), 0, 20000, 0, 2, \
				  { Y_SCAN(22080u, s, 0), Y_SCAN(22080u + 3u * (s), s, 1) } }

const sstv_mode_def_t sstv_modes[SSTV_MODES] = {
	[SSTV_ROBOT36] = { "Robot 36", 8, 320, 240, 1, 150000, 0, 9000, 0, 1, { Y_SCAN(12000, 88000, 0) } },
	[SSTV_ROBOT72] = { "Robot 72", 12, 320, 240, 1, 300000, 0, 9000, 0, 1, { Y_SCAN(12000, 138000, 0) } },
	[SSTV_MARTIN1] = { "Martin 1", 44, 320, 256, 1, 446446, 0, 4862, 0, 3, RGB(5434, 152438, 299442, 146432) },
	[SSTV_MARTIN2] = { "Martin 2", 40, 320, 256, 1, 226798, 0, 4862, 0, 3, RGB(5434, 79222, 153010, 73216) },
	[SSTV_SCOTTIE1] = { "Scottie 1", 60, 320, 256, 1, 428220, 279480, 9000, 9000, 3, RGB(1500, 141240, 289980, 138240) },
	[SSTV_SCOTTIE2] = { "Scottie 2", 56, 320, 256, 1, 277692, 179128, 9000, 9000, 3, RGB(1500, 91064, 189628, 88064) },
	[SSTV_SCOTTIE_DX] = { "Scottie DX", 76, 320, 256, 1, 1050300, 694200, 9000, 9000, 3,
			      RGB(1500, 348600, 704700, 345600) },
	[SSTV_PD50] = PD("PD 50", 93, 320, 256, 91520u),
	[SSTV_PD90] = PD("PD 90", 99, 320, 256, 170240u),
	[SSTV_PD120] = PD("PD 120", 95, 640, 496, 121600u),
	[SSTV_PD180] = PD("PD 180", 96, 640, 496, 183040u),
};

uint8_t sstv_mode_by_vis(uint8_t vis)
{
	for (uint8_t i = 0; i < SSTV_MODES; i++) {
		if (sstv_modes[i].vis == vis)
			return i;
	}
	return SSTV_MODES;
}

uint16_t sstv_rows(uint8_t mode, uint16_t out_w)
{
	if (mode >= SSTV_MODES)
		return 0;
	const sstv_mode_def_t *m = &sstv_modes[mode];
	return (uint16_t)((uint32_t)m->lines * out_w / m->width);
}

// Microseconds as 1/256 samples (8 per ms): the longest period, Scottie DX's 1.05 s, is 2.2 million
static int32_t q8(uint32_t us)
{
	return (int32_t)(us * 256u / 125u);
}

// atan of r (Q14, 0..1) in 65536ths of a turn: pi/4 r + r (1 - r) (0.2447 + 0.0663 r), within 0.0015 rad (2 Hz here)
static int32_t atan_t(int32_t r)
{
	int32_t k = (r * (16384 - r)) >> 14;
	return ((r * 8192) >> 14) + ((k * (2552 + ((691 * r) >> 14))) >> 14);
}

static int32_t bits_of(uint32_t v)
{
	return v == 0 ? 0 : 32 - __builtin_clz(v);
}

// The angle of x + jy in 65536ths of a turn
static int32_t atan2_t(int32_t y, int32_t x)
{
	uint32_t ax = (uint32_t)(x < 0 ? -x : x), ay = (uint32_t)(y < 0 ? -y : y);
	if (ax == 0 && ay == 0)
		return 0;
	int32_t sh = bits_of(ax > ay ? ax : ay) - 16;	// both under 2^16: the ratio's shift stays in 32 bits
	if (sh > 0) {
		ax >>= sh;
		ay >>= sh;
	}
	int32_t a = ax >= ay ? atan_t((int32_t)((ay << 14) / ax)) : 16384 - atan_t((int32_t)((ax << 14) / ay));
	if (x < 0)
		a = 32768 - a;
	return y < 0 ? -a : a;
}

// One sample in: the frequency it carries (angle units). The mixer takes 1700 Hz off, the low pass keeps the band,
// and the angle from the last output to this one is the frequency
static int32_t front(sstv_dec_t *d, int16_t x, int32_t last)
{
	uint32_t m = d->osc;
	int32_t c = sin80[m + 20u < OSC_N ? m + 20u : m - (OSC_N - 20u)], s = sin80[m];
	d->osc = m + OSC_STEP < OSC_N ? m + OSC_STEP : m - (OSC_N - OSC_STEP);
	uint32_t p = d->pos == 0 ? SSTV_TAPS - 1u : d->pos - 1u;
	d->pos = p;
	int16_t mi = (int16_t)(((int32_t)x * c) >> 15), mq = (int16_t)(-((int32_t)x * s) >> 15);
	d->hi[p] = d->hi[p + SSTV_TAPS] = mi;
	d->hq[p] = d->hq[p + SSTV_TAPS] = mq;
	const int16_t *wi = &d->hi[p], *wq = &d->hq[p];
	int32_t si = 0, sq = 0;
	for (unsigned k = 0; k < SSTV_TAPS; k++) {
		si += fir[k] * wi[k];
		sq += fir[k] * wq[k];
	}
	si >>= 15;
	sq >>= 15;
	uint32_t ai = (uint32_t)(si < 0 ? -si : si), aq = (uint32_t)(sq < 0 ? -sq : sq);
	int32_t n = bits_of(ai > aq ? ai : aq);
	if (n == 0)
		return last;	// silence: no angle, the frequency as it was
	// Each sample to 12 bits: the angle between two doesn't depend on their lengths, and the products stay in 32 bits
	if (n > 12) {
		si >>= n - 12;
		sq >>= n - 12;
	} else {	// (a multiply: shifting a negative number left is undefined in C)
		si *= (int32_t)1 << (12 - n);
		sq *= (int32_t)1 << (12 - n);
	}
	int32_t re = si * d->pi + sq * d->pq, im = sq * d->pi - si * d->pq;
	d->pi = si;
	d->pq = sq;
	return atan2_t(im, re);
}

static void listen(sstv_dec_t *d)
{
	d->state = SSTV_IDLE;
	d->leader = d->gap = 0;
	d->cand = false;
}

void sstv_dec_init(sstv_dec_t *d, uint16_t out_w, sstv_row_fn fn, void *ctx)
{
	memset(d, 0, sizeof *d);
	d->out_w = out_w > SSTV_W_MAX ? SSTV_W_MAX : out_w;
	d->row_fn = fn;
	d->ctx = ctx;
	d->mode = SSTV_MODES;
	listen(d);
}

void sstv_dec_reset(sstv_dec_t *d)
{
	listen(d);
}

static uint8_t parity(uint8_t v)
{
	v ^= v >> 4;
	v ^= v >> 2;
	v ^= v >> 1;
	return v & 1u;
}

static void picture_start(sstv_dec_t *d, uint8_t mode, uint32_t until_end)
{
	const sstv_mode_def_t *m = &sstv_modes[mode];
	d->state = SSTV_PICTURE;
	d->end = SSTV_END_NONE;
	d->mode = mode;
	d->period = 0;
	d->periods = (uint16_t)(m->lines / m->per_period);
	d->period_q8 = q8(m->period_us);
	d->sync_end_q8 = q8(m->sync_us + m->sync_len_us);
	for (uint8_t i = 0; i < m->scans; i++) {
		d->scan_at_q8[i] = q8(m->scan[i].start_us);
		d->scan_len_q8[i] = q8(m->scan[i].len_us);
	}
	d->pos_q8 = -(int32_t)(until_end * 256u) - q8(m->first_us);
	d->scan = 0;
	d->bin = -1;
	d->rows = sstv_rows(mode, d->out_w);
	d->sync_cnt = 0;
	d->sync_min = (uint16_t)(m->sync_len_us * 8u / 1000u * 3u / 5u);	// 60 % of it
	d->synced = false;
	d->no_sync = 0;
	d->jitter = d->jitter_n = 0;
	memset(d->gray, 0, sizeof d->gray);
}

// The header: the leader, then a start bit, seven bits of the code (LSB first, 1100 Hz a 1), even parity, a stop bit
static void header_step(sstv_dec_t *d, int32_t a, int32_t s)
{
	if (s >= A_LEAD_LO && s <= A_LEAD_HI) {
		if (d->leader < 8u * VIS_LEADER)
			d->leader++;
		d->gap = 0;
	} else if (d->leader != 0 && ++d->gap > VIS_GAP) {
		d->leader = d->gap = 0;
	}
	if (!d->cand) {
		if (d->leader >= VIS_LEADER && s < A_START) {
			d->cand = true;
			d->cand_n = 0;
			d->bit_sum = 0;
			d->bit_cnt = 0;
			d->bits = 0;
		}
		return;
	}
	// Bit k is read over its middle (7.5 to 22.5 ms of it), where neither neighbor reaches
	uint32_t n = d->cand_n++, k = n / VIS_BIT, in = n - k * VIS_BIT;
	if (in >= VIS_BIT / 4u && in < VIS_BIT * 3u / 4u) {
		d->bit_sum += a;
		d->bit_cnt++;
	}
	if (in != VIS_BIT * 3u / 4u - 1u)
		return;
	int32_t avg = d->bit_sum / (int32_t)d->bit_cnt;
	d->bit_sum = 0;
	d->bit_cnt = 0;
	bool tone = avg >= A_LOW && avg <= A_START;	// one of the header's tones, not noise or the leader
	if (k == 0) {
		if (!tone)
			d->cand = false;	// the 10 ms break between the leader's halves, or noise: the leader goes on
		return;
	}
	if (k <= 8u) {
		if (!tone) {
			listen(d);
			return;
		}
		if (avg < A_BIT)
			d->bits |= (uint16_t)(1u << (k - 1u));
		return;
	}
	// The stop bit
	uint8_t code = (uint8_t)(d->bits & 0x7Fu), mode = sstv_mode_by_vis(code);
	listen(d);
	if (!tone || parity(code) != ((d->bits >> 7) & 1u) || mode >= SSTV_MODES)
		return;
	// The stop bit ends 10 bits after the start bit began, which the smoothed frequency showed VIS_LAG samples late
	picture_start(d, mode, 10u * VIS_BIT - VIS_LAG - n - 1u);
}

// A gray value from a pixel's mean frequency
static uint8_t gray_of(int32_t sum, uint16_t cnt)
{
	int32_t v = (sum / (int32_t)cnt - A_BLACK) * 255 / (A_WHITE - A_BLACK);
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Pixels from .. to - 1 of the line from what a scan carries: gray itself, or its part of gray from a color
static void put(sstv_dec_t *d, uint8_t what, int32_t from, int32_t to, uint8_t v)
{
	static const uint8_t w[4] = { 0, 150, 29, 77 };	// green, blue, red (ITU-R BT.601), 256ths
	if (to <= from)
		to = from + 1;
	if (to > d->out_w)
		to = d->out_w;
	uint32_t part = ((uint32_t)v * w[what] + 128u) >> 8;
	for (int32_t i = from; i < to; i++) {
		if (what == SSTV_SCAN_Y) {
			d->gray[i] = v;
		} else if (what == SSTV_SCAN_G) {
			d->gray[i] = (uint8_t)part;
		} else {
			uint32_t g = d->gray[i] + part;
			d->gray[i] = (uint8_t)(g > 255u ? 255u : g);
		}
	}
}

// A scan done: its last pixel to the end of the line, and the line out if it is complete
static void scan_end(sstv_dec_t *d, const sstv_scan_t *sc)
{
	if (d->bin >= 0 && d->bin_cnt != 0)
		put(d, sc->what, d->bin, d->out_w, gray_of(d->bin_sum, d->bin_cnt));
	d->bin = -1;
	if (!sc->last || d->rows == 0)
		return;
	const sstv_mode_def_t *m = &sstv_modes[d->mode];
	uint32_t line = (uint32_t)d->period * m->per_period + sc->line;
	uint32_t row = line * d->rows / m->lines;
	// Each output row from the first picture line that falls on it
	if (line != 0 && (line - 1u) * d->rows / m->lines == row)
		return;
	if (d->row_fn != NULL)
		d->row_fn(d->ctx, (uint16_t)row, d->gray, d->out_w);
}

// The end of a sync: the period's timing back on it, half the error at a time (one noisy edge moves it little)
static void sync_seen(sstv_dec_t *d)
{
	int32_t err = d->pos_q8 - SYNC_LAG_Q8 - d->sync_end_q8;
	if (err > d->period_q8 / 2)
		err -= d->period_q8;
	else if (err < -d->period_q8 / 2)
		err += d->period_q8;
	if (err > q8(SYNC_TOL_US) || err < -q8(SYNC_TOL_US))
		return;
	d->pos_q8 -= err / 2;
	d->synced = true;
}

static void picture_step(sstv_dec_t *d, int32_t a, int32_t s, uint32_t jump)
{
	const sstv_mode_def_t *m = &sstv_modes[d->mode];
	d->jitter += jump;
	d->jitter_n++;
	if (s < A_SYNC_EDGE) {
		if (d->sync_cnt < 0xFFFFu)
			d->sync_cnt++;
	} else {
		if (d->sync_cnt >= d->sync_min)
			sync_seen(d);
		d->sync_cnt = 0;
	}
	d->pos_q8 += 256;
	if (d->pos_q8 >= d->period_q8) {
		// The scans still open end with the period
		for (; d->scan < m->scans; d->scan++)
			scan_end(d, &m->scan[d->scan]);
		d->pos_q8 -= d->period_q8;
		d->scan = 0;
		bool good = d->synced && d->jitter / d->jitter_n < JITTER_NOISE;
		d->no_sync = good ? 0u : (uint16_t)(d->no_sync + 1u);
		d->synced = false;
		d->jitter = d->jitter_n = 0;
		if (++d->period >= d->periods || d->no_sync >= SSTV_LOST_PERIODS) {
			d->end = d->period >= d->periods ? SSTV_END_DONE : SSTV_END_LOST;
			listen(d);
			return;
		}
	}
	while (d->scan < m->scans) {
		int32_t rel = d->pos_q8 - d->scan_at_q8[d->scan], len = d->scan_len_q8[d->scan];
		if (rel < 0)
			return;		// not yet
		if (rel >= len) {
			scan_end(d, &m->scan[d->scan]);
			d->scan++;
			continue;
		}
		int32_t bin = rel * d->out_w / len;
		if (bin != d->bin) {
			if (d->bin >= 0 && d->bin_cnt != 0)
				put(d, m->scan[d->scan].what, d->bin, bin, gray_of(d->bin_sum, d->bin_cnt));
			d->bin = (int16_t)bin;
			d->bin_sum = 0;
			d->bin_cnt = 0;
		}
		d->bin_sum += a;
		d->bin_cnt++;
		return;
	}
}

void sstv_dec_feed(sstv_dec_t *d, const int16_t *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		int16_t x = s[i];
		uint16_t mag = (uint16_t)(x < 0 ? -(int32_t)x : x);
		if (mag > d->peak)
			d->peak = mag;
		int32_t a = front(d, x, d->angle);
		if (d->track != NULL)
			d->track(d->track_ctx, a);
		uint32_t jump = (uint32_t)(a > d->angle ? a - d->angle : d->angle - a);
		d->angle = a;
		d->smooth += (a - d->smooth) / 4;
		if (d->state == SSTV_PICTURE)
			picture_step(d, a, d->smooth, jump);
		else
			header_step(d, a, d->smooth);
	}
}

uint16_t sstv_dec_lines_done(const sstv_dec_t *d)
{
	if (d->mode >= SSTV_MODES)
		return 0;
	return (uint16_t)(d->period * sstv_modes[d->mode].per_period);
}

uint16_t sstv_dec_peak(sstv_dec_t *d)
{
	uint16_t p = d->peak;
	d->peak = 0;
	return p;
}

sstv_end_t sstv_dec_end(const sstv_dec_t *d)
{
	return (sstv_end_t)d->end;
}
