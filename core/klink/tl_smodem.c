// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Kerchunk Deck Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
#include "tl_smodem.h"
#include <string.h>

// ---- Transmit -----------------------------------------------------------------------------------------------------
static void put_bit(tl_smod_tx_t *t, unsigned v)
{
	if (t->nbits >= TL_SMOD_MAX_BITS)
		return;
	if (v)
		t->bits[t->nbits >> 3] |= (uint8_t)(0x80u >> (t->nbits & 7));
	t->nbits++;
}

static void put_word(tl_smod_tx_t *t, uint32_t w, unsigned n)
{
	for (int i = (int)n - 1; i >= 0; i--)
		put_bit(t, (w >> i) & 1u);
}

static void put_preamble(tl_smod_tx_t *t, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		put_bit(t, (i & 1u) ? 0 : 1);
}

static void put_chips(tl_smod_tx_t *t, const uint8_t *data, unsigned n)
{
	uint8_t chips[2];
	for (unsigned i = 0; i < n; i++) {
		tl_man_encode(&data[i], 1, chips);
		put_word(t, chips[0], 8);
		put_word(t, chips[1], 8);
	}
}

bool tl_smod_tx_begin(tl_smod_tx_t *t, const tl_smod_tx_cfg_t *cfg, const uint8_t hdr[TL_HDR_LEN],
		      const uint8_t *const *blocks, unsigned nblk, unsigned blen)
{
	memset(t, 0, sizeof(*t));
	t->cfg = *cfg;
	if (nblk > TL_MAX_BLK || blen > 127)
		return false;
	uint32_t need = 32 + 16u * TL_HDR_LEN + nblk * (TL_MANCH_GAP_CHIPS + 32 + 16u * blen);
	if (need > TL_SMOD_MAX_BITS)
		return false;
	put_word(t, tl_man_word16(TL_SYNC_HDR_WORD), 32);	// after the lead-in, which tl_smod_tx_read makes
	put_chips(t, hdr, TL_HDR_LEN);
	for (unsigned b = 0; b < nblk; b++) {
		put_preamble(t, TL_MANCH_GAP_CHIPS);
		put_word(t, tl_man_word16(TL_SYNC_BLK_WORD), 32);
		put_chips(t, blocks[b], blen);
	}
	t->tail = 40;	// 5 ms so the last chip leaves the filters
	return true;
}

uint32_t tl_smod_tx_samples(const tl_smod_tx_t *t)
{
	return (t->cfg.leadin + t->nbits) * TL_SMOD_SPC + 40;
}

size_t tl_smod_tx_read(tl_smod_tx_t *t, int16_t *pcm, size_t n)
{
	size_t o = 0;
	while (o < n) {
		int32_t x;
		bool lead = t->lead < t->cfg.leadin;
		if (lead || t->pos < t->nbits) {
			// the lead-in: alternating chips, a 1 first; then the stored chips
			unsigned v = lead ? (t->lead & 1u) ^ 1u : (t->bits[t->pos >> 3] >> (7 - (t->pos & 7))) & 1u;
			if (t->cfg.invert)
				v ^= 1u;
			x = v ? t->cfg.amp : -t->cfg.amp;
			if (++t->sub >= TL_SMOD_SPC) {
				t->sub = 0;
				if (lead)
					t->lead++;
				else
					t->pos++;
			}
		} else if (t->tail) {
			t->tail--;
			x = 0;
		} else {
			break;
		}
		// [1 2 1] / 4 smoothing keeps the edges inside the audio band
		int32_t y = (x + 2 * t->z[0] + t->z[1]) / 4;
		t->z[1] = t->z[0];
		t->z[0] = x;
		if (t->cfg.deemph) {
			// one pole at 500 Hz (alpha 0.325, Q15), so a transmitter's pre-emphasis brings the square back
			t->lp += ((y - t->lp) * 10650) / 32768;
			y = t->lp * 2;
		}
		if (y > 32767)
			y = 32767;
		if (y < -32768)
			y = -32768;
		pcm[o++] = (int16_t)y;
	}
	return o;
}

// ---- Receive ------------------------------------------------------------------------------------------------------
void tl_smod_rx_init(tl_smod_rx_t *r)
{
	memset(r, 0, sizeof(*r));
	for (int i = 0; i < TL_SMOD_PATHS; i++) {
		r->p[i].hp = (uint8_t)i;
		r->p[i].amp = 64;
		r->p[i].lockq = TL_SMOD_SPC * 128;
	}
	r->last_ok_chip = 0x80000000u;
}

void tl_smod_rx_set_preemph(tl_smod_rx_t *r, bool on)
{
	r->preemph = on;
	r->pe_prev = 0;
}

void tl_smod_rx_expect(tl_smod_rx_t *r, unsigned nblk, unsigned blen)
{
	r->blocks_left = (uint8_t)nblk;
	r->blen = (uint8_t)blen;
	r->want_block = nblk > 0;
	r->block_window = nblk * (TL_MANCH_GAP_CHIPS + 32 + 16u * blen) + 600u;
}

static unsigned popc32(uint32_t v)
{
	unsigned c = 0;
	while (v) {
		v &= v - 1;
		c++;
	}
	return c;
}

static void start_bytes(tl_smod_rx_t *r, tl_smod_path_t *p, bool block, bool inverted)
{
	p->st = TL_SMOD_BYTES;
	p->inverted = inverted;
	p->ev.kind = block ? TL_SMOD_EV_BLOCK : TL_SMOD_EV_HEADER;
	p->need = block ? r->blen : TL_HDR_LEN;
	p->got = 0;
	p->bitn = 0;
	p->cur = 0;
	p->curbad = 0;
	p->half = 0;
	p->ev.inverted = inverted;
	p->ev.level = (int16_t)(p->amp > 32767 ? 32767 : p->amp);
}

static void frame_done(tl_smod_rx_t *r, tl_smod_path_t *p, tl_smod_cb_t cb, void *ctx)
{
	p->ev.len = p->need;
	p->st = TL_SMOD_HUNT;
	p->shreg = 0;
	// The other path's copy of a frame just delivered: drop it
	if ((uint32_t)(r->chips - r->last_ok_chip) < 120u && r->last_ok_kind == p->ev.kind)
		return;
	uint8_t blen = 0;
	int res = cb ? cb(ctx, &p->ev, &blen) : -1;
	if (res < 0)
		return;
	r->last_ok_chip = r->chips;
	r->last_ok_kind = p->ev.kind;
	if (p->ev.kind == TL_SMOD_EV_HEADER) {
		if (res > 0)
			tl_smod_rx_expect(r, (unsigned)res, blen);
		else
			r->want_block = false;
	} else if (r->blocks_left) {
		if (--r->blocks_left == 0)
			r->want_block = false;
	}
}

static void chip(tl_smod_rx_t *r, tl_smod_path_t *p, int32_t v, tl_smod_cb_t cb, void *ctx)
{
	p->shreg = (p->shreg << 1) | (v > 0 ? 1u : 0u);
	if (p->st == TL_SMOD_HUNT) {
		uint32_t hs = tl_man_word16(TL_SYNC_HDR_WORD);
		unsigned dh = popc32(p->shreg ^ hs), dhi = popc32(p->shreg ^ ~hs);
		if (r->want_block) {
			uint32_t bs = tl_man_word16(TL_SYNC_BLK_WORD);
			unsigned db = popc32(p->shreg ^ bs), dbi = popc32(p->shreg ^ ~bs);
			if (db <= 2 || dbi <= 2) {
				start_bytes(r, p, true, dbi < db);
				return;
			}
		}
		if (dh <= 2 || dhi <= 2)
			start_bytes(r, p, false, dhi < dh);
		return;
	}
	if (p->half == 0) {
		p->first = v;
		p->half = 1;
		return;
	}
	p->half = 0;
	int32_t d = p->first - v;	// "10" is a one: the first chip high
	if (p->inverted)
		d = -d;
	int32_t mag = d < 0 ? -d : d;
	p->amp += (mag / 2 - p->amp) / 16;
	p->cur = (uint8_t)((p->cur << 1) | (d > 0 ? 1u : 0u));
	if (mag < p->amp / 3)
		p->curbad = 1;	// a weak or broken pair: the Reed-Solomon treats the byte as erased
	if (++p->bitn < 8)
		return;
	p->ev.buf[p->got] = p->cur;
	p->ev.bad[p->got] = p->curbad;
	p->got++;
	p->bitn = 0;
	p->cur = 0;
	p->curbad = 0;
	if (p->got >= p->need)
		frame_done(r, p, cb, ctx);
}

static void path_sample(tl_smod_rx_t *r, tl_smod_path_t *p, int32_t x, tl_smod_cb_t cb, void *ctx)
{
	const int32_t full = TL_SMOD_SPC * 256;
	if (p->hp == 1) {
		// two first-order high passes at 600 Hz (a = 0.624, Q15 20454): hum down about 9 dB more than the chips
		for (int s = 0; s < 2; s++) {
			int32_t y = (int32_t)(((int64_t)20454 * (p->hy[s][0] + x - p->hx[s][0])) >> 15);
			p->hx[s][0] = x;
			p->hy[s][0] = y;
			x = y;
		}
	} else if (p->hp == 2) {
		// 4th-order Butterworth at 600 Hz, Q14: -19 dB at 350 Hz, -4 dB at 500 Hz, flat from 1 kHz
		static const int32_t B[2][3] = { { 10914, -21827, 10914 }, { 13198, -26396, 13198 } };
		static const int32_t A[2][2] = { { -20569, 6701 }, { -24875, 11534 } };
		for (int s = 0; s < 2; s++) {
			int64_t acc = (int64_t)B[s][0] * x + (int64_t)B[s][1] * p->hx[s][0] + (int64_t)B[s][2] * p->hx[s][1] -
				      (int64_t)A[s][0] * p->hy[s][0] - (int64_t)A[s][1] * p->hy[s][1];
			int32_t y = (int32_t)(acc >> 14);
			p->hx[s][1] = p->hx[s][0];
			p->hx[s][0] = x;
			p->hy[s][1] = p->hy[s][0];
			p->hy[s][0] = y;
			x = y;
		}
	}
	// A zero crossing is a chip boundary: pull the phase so the crossing sits half a sample before it, which
	// centers each chip's four samples. Once locked, crossings far from a boundary are ignored
	if ((x >= 0) != (p->prev >= 0) && x != p->prev) {
		int32_t frac = (int32_t)(((int64_t)p->prev * 256) / (p->prev - x));
		int32_t ph = p->phase - 256 + frac + 128;
		int32_t err = ph < full / 2 ? ph : ph - full;
		int32_t aerr = err < 0 ? -err : err;
		p->lockq += (aerr - p->lockq) / 8;
		bool locked = p->lockq < full / 6;
		if (!locked || aerr < full / 4) {
			int32_t k = p->st == TL_SMOD_HUNT ? (locked ? 8 : 4) : 16;
			p->phase -= err / k;
		}
	}
	p->prev = x;
	p->acc += x;
	p->phase += 256;
	if (p->phase >= full) {
		p->phase -= full;
		if (p == &r->p[0]) {
			r->chips++;
			if (r->want_block) {
				if (r->block_window == 0) {
					r->want_block = false;
					r->blocks_left = 0;
				} else {
					r->block_window--;
				}
			}
		}
		chip(r, p, p->acc, cb, ctx);
		p->acc = 0;
	}
}

void tl_smod_rx_push(tl_smod_rx_t *r, const int16_t *pcm, size_t n, tl_smod_cb_t cb, void *ctx)
{
	for (size_t i = 0; i < n; i++) {
		int32_t in = pcm[i];
		if (r->preemph) {
			int32_t y = 3 * (in - ((r->pe_prev * 27853) >> 15));	// 1 - 0.85/z: about unity at 1 kHz
			r->pe_prev = in;
			in = y;
		}
		for (int k = 0; k < TL_SMOD_PATHS; k++)
			path_sample(r, &r->p[k], in, cb, ctx);
	}
}
