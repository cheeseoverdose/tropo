// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Kerchunk Deck Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
#include "tl_frame.h"
#include "tl_rs.h"
#include <string.h>
#include <ctype.h>

// Sensitivities are conservative estimates for an SX1262 (about 6 dB noise figure); the shared level's is for its
// +-4 kHz FSK as the SX1262 hears it. Real numbers come from bench tests.
const tl_level_t tl_levels[TL_L_COUNT] = {
	[TL_L_SHARED] = { TL_MOD_MANCH, 2000, 4000, 0, TL_MANCH_GAP_CHIPS, 127, -116, 1000, "1k shared" },
	[TL_L_LORA9]  = { TL_MOD_LORA, 20833, 0, 9, 8, 128, -134, 290, "LoRa 0.3k" },
	[TL_L_LORA7]  = { TL_MOD_LORA, 20833, 0, 7, 8, 255, -129, 900, "LoRa 0.9k" },
	[TL_L_LORA5]  = { TL_MOD_LORA, 20833, 0, 5, 12, 255, -124, 2600, "LoRa 2.6k" },
	[TL_L_FSK4K8] = { TL_MOD_FSK, 4800, 2400, 0, TL_FSK_PREAMBLE, 255, -116, 4800, "4.8k" },
	[TL_L_FSK9K6] = { TL_MOD_FSK, 9600, 2400, 0, TL_FSK_PREAMBLE, 255, -113, 9600, "9.6k" },
	[TL_L_FSK15K] = { TL_MOD_FSK, 15000, 3750, 0, TL_FSK_PREAMBLE, 255, -111, 15000, "15k" },
	// The weak-signal levels. A block's most bytes keep one block near 9 s at SF10, 11 s at SF11, 20 s at SF12 and
	// 40 s at the narrow SF12 (half the bandwidth: twice as long, and 3 dB deeper)
	[TL_L_LORA10] = { TL_MOD_LORA, 20833, 0, 10, 8, 120, -137, 160, "LoRa 160" },
	[TL_L_LORA11] = { TL_MOD_LORA, 20833, 0, 11, 8, 80, -139, 90, "LoRa 90" },
	[TL_L_LORA12] = { TL_MOD_LORA, 20833, 0, 12, 8, 80, -142, 50, "LoRa 50" },
	[TL_L_LORA12N] = { TL_MOD_LORA, 10417, 0, 12, 8, 80, -145, 25, "LoRa 25 narrow" },
	// The wide levels. A longer preamble than the other FSK levels': at these speeds it is what gives the receiver
	// the time to read one block out of the chip before the next one's bytes arrive (about 2.5 ms)
	[TL_L_FSK38K] = { TL_MOD_FSK, 38400, 9600, 0, 96, 255, -107, 38400, "38k wide" },
	[TL_L_FSK100K] = { TL_MOD_FSK, 100000, 25000, 0, 240, 255, -103, 100000, "100k wide" },
	[TL_L_FSK300K] = { TL_MOD_FSK, 300000, 75000, 0, 720, 255, -98, 300000, "300k wide" },
};

const uint8_t tl_ladder[TL_LADDER_LEN] = { TL_L_LORA12N, TL_L_LORA12, TL_L_LORA11, TL_L_LORA10, TL_L_LORA9, TL_L_LORA7,
					   TL_L_LORA5, TL_L_FSK4K8, TL_L_FSK9K6, TL_L_FSK15K, TL_L_FSK38K, TL_L_FSK100K,
					   TL_L_FSK300K };

int tl_rung(uint8_t level)
{
	if (level == TL_L_SHARED)
		level = TL_L_FSK4K8;
	for (int i = 0; i < TL_LADDER_LEN; i++)
		if (tl_ladder[i] == level)
			return i;
	return 0;
}

bool tl_calling_ok(uint8_t level)
{
	return level == TL_L_SHARED || level == TL_L_LORA7 || level == TL_L_LORA11 || level == TL_L_LORA12 ||
	       level == TL_L_LORA12N || level == TL_L_FSK100K;
}

bool tl_weak(uint8_t level) { return level >= TL_L_LORA10 && level <= TL_L_LORA12N; }
bool tl_wide(uint8_t level) { return level == TL_L_FSK38K || level == TL_L_FSK100K || level == TL_L_FSK300K; }
bool tl_top_ok(uint8_t level) { return level < TL_L_COUNT && !tl_weak(level); }

int tl_floor_rung(uint8_t calling)
{
	if (calling == TL_L_SHARED || calling == TL_L_LORA7 || calling >= TL_L_COUNT)
		return tl_rung(TL_L_LORA9);
	return tl_rung(calling);
}

// ---- Manchester ---------------------------------------------------------------------------------------------------
static uint16_t man_byte(uint8_t b)
{
	uint16_t w = 0;
	for (int i = 7; i >= 0; i--)
		w = (uint16_t)((w << 2) | ((b >> i) & 1 ? 2u : 1u));	// 1 -> 10, 0 -> 01
	return w;
}

void tl_man_encode(const uint8_t *in, size_t n, uint8_t *out)
{
	for (size_t i = 0; i < n; i++) {
		uint16_t w = man_byte(in[i]);
		out[2 * i] = (uint8_t)(w >> 8);
		out[2 * i + 1] = (uint8_t)w;
	}
}

uint32_t tl_man_word16(uint16_t w)
{
	return ((uint32_t)man_byte((uint8_t)(w >> 8)) << 16) | man_byte((uint8_t)w);
}

size_t tl_man_decode(const uint8_t *chips, size_t n, uint8_t *out, uint8_t *bad)
{
	size_t nbad = 0;
	for (size_t i = 0; i < n; i++) {
		uint16_t w = (uint16_t)((chips[2 * i] << 8) | chips[2 * i + 1]);
		uint8_t b = 0, e = 0;
		for (int k = 7; k >= 0; k--) {
			unsigned pair = (w >> (2 * k)) & 3u;
			b = (uint8_t)(b << 1);
			if (pair == 2)
				b |= 1;
			else if (pair != 1)
				e = 1;		// 00 or 11: a chip was flipped
		}
		out[i] = b;
		if (bad)
			bad[i] = e;
		nbad += e;
	}
	return nbad;
}

// ---- CRC ---------------------------------------------------------------------------------------------------------
uint16_t tl_crc16(const uint8_t *p, size_t n)
{
	uint16_t crc = 0xFFFF;
	while (n--) {
		crc ^= (uint16_t)(*p++ << 8);
		for (int i = 0; i < 8; i++)
			crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
	}
	return crc;
}

// ---- Callsigns ----------------------------------------------------------------------------------------------------
static void call_split(const char *call, char base[7], unsigned *ssid)
{
	size_t i = 0;
	*ssid = 0;
	while (*call == ' ')
		call++;
	for (; *call && *call != '-' && i < 6; call++)
		base[i++] = (char)toupper((unsigned char)*call);
	base[i] = 0;
	while (*call && *call != '-')
		call++;
	if (*call == '-') {
		unsigned v = 0;
		for (call++; *call >= '0' && *call <= '9'; call++)
			v = v * 10 + (unsigned)(*call - '0');
		*ssid = v;
	}
}

bool tl_call_pack(const char *call, uint8_t out[5])
{
	char base[7];
	unsigned ssid;
	call_split(call, base, &ssid);
	if (base[0] == 0 || ssid > 15)
		return false;
	uint64_t v = 0;
	size_t len = strlen(base);
	for (size_t i = 0; i < 6; i++) {
		char c = i < len ? base[i] : ' ';
		if (c < 0x20 || c > 0x5F)
			return false;
		v = (v << 6) | (uint64_t)(c - 0x20);
	}
	v = (v << 4) | ssid;
	for (int i = 4; i >= 0; i--) {
		out[i] = (uint8_t)v;
		v >>= 8;
	}
	return true;
}

void tl_call_unpack(const uint8_t in[5], char out[TL_CALL_LEN])
{
	uint64_t v = 0;
	for (int i = 0; i < 5; i++)
		v = (v << 8) | in[i];
	unsigned ssid = (unsigned)(v & 15);
	v >>= 4;
	char base[7];
	for (int i = 5; i >= 0; i--) {
		base[i] = (char)((v & 63) + 0x20);
		v >>= 6;
	}
	base[6] = 0;
	int len = 6;
	while (len > 0 && base[len - 1] == ' ')
		base[--len] = 0;
	size_t o = 0;
	for (int i = 0; i < len; i++)
		out[o++] = base[i];
	if (ssid) {
		out[o++] = '-';
		if (ssid >= 10)
			out[o++] = '1';
		out[o++] = (char)('0' + ssid % 10);
	}
	out[o] = 0;
}

bool tl_call_equal(const char *a, const char *b)
{
	char ba[7], bb[7];
	unsigned sa, sb;
	call_split(a, ba, &sa);
	call_split(b, bb, &sb);
	return sa == sb && strcmp(ba, bb) == 0;
}

// ---- Header -------------------------------------------------------------------------------------------------------
void tl_hdr_encode(const tl_hdr_t *h, uint8_t out[TL_HDR_LEN])
{
	memset(out, 0, TL_HDR_LEN);
	out[0] = (uint8_t)(0x40u | (h->kind & 0x3Fu));
	if (!tl_call_pack(h->src, out + 1))
		memset(out + 1, 0, 5);
	if (!tl_call_pack(h->dst, out + 6))
		memset(out + 6, 0, 5);
	out[11] = (uint8_t)((h->top << 4) | (h->level & 0x0F));
	if (h->kind == TL_K_ACK) {
		out[12] = (uint8_t)h->bitmap;
		out[13] = (uint8_t)(h->bitmap >> 8);
		out[14] = h->burst;
		out[15] = h->rssi;
	} else {
		out[12] = (uint8_t)((h->nblk & 0x1F) | (h->flags << 5));
		out[13] = h->blen;
		out[14] = h->burst;
		out[15] = 0;
	}
	tl_rs_encode(out, TL_HDR_INFO, out + TL_HDR_INFO, TL_HDR_PAR);
}

static int collect_eras(const uint8_t *bad, unsigned n, unsigned max, uint16_t *eras)
{
	unsigned ne = 0;
	if (!bad)
		return 0;
	for (unsigned i = 0; i < n; i++)
		if (bad[i]) {
			if (ne >= max)
				return -1;	// too many to use: decode as errors only
			eras[ne++] = (uint16_t)i;
		}
	return (int)ne;
}

static bool rs_fix(uint8_t *buf, unsigned n, unsigned nroots, const uint8_t *bad)
{
	uint16_t eras[TL_RS_MAX_ROOTS];
	int ne = collect_eras(bad, n, nroots, eras);
	uint8_t keep[255];
	memcpy(keep, buf, n);
	if (ne > 0 && tl_rs_decode(buf, n, nroots, eras, (unsigned)ne) >= 0)
		return true;
	memcpy(buf, keep, n);
	if (tl_rs_decode(buf, n, nroots, NULL, 0) >= 0)
		return true;
	memcpy(buf, keep, n);
	return false;
}

bool tl_hdr_decode(uint8_t buf[TL_HDR_LEN], const uint8_t *bad, tl_hdr_t *h)
{
	if (!rs_fix(buf, TL_HDR_LEN, TL_HDR_PAR, bad))
		return false;
	if ((buf[0] & 0xC0u) != 0x40u)
		return false;
	memset(h, 0, sizeof(*h));
	h->kind = buf[0] & 0x3Fu;
	if (h->kind < TL_K_DATA || h->kind > TL_K_ACK)
		return false;
	tl_call_unpack(buf + 1, h->src);
	tl_call_unpack(buf + 6, h->dst);
	if (h->src[0] == 0)
		return false;
	h->level = buf[11] & 0x0F;
	h->top = buf[11] >> 4;
	if (h->level >= TL_L_COUNT)
		return false;
	if (!tl_top_ok(h->top))	// a top level is one of the fast ones (a weak-signal level is never one)
		h->top = TL_L_FSK15K;
	if (h->kind == TL_K_ACK) {
		h->bitmap = (uint16_t)(buf[12] | (buf[13] << 8));
		h->burst = buf[14];
		h->rssi = buf[15];
	} else {
		h->nblk = buf[12] & 0x1F;
		h->flags = buf[12] >> 5;
		h->blen = buf[13];
		h->burst = buf[14];
		if (h->nblk > TL_MAX_BLK)
			return false;
		if (h->nblk && (h->blen < TL_BLK_HEAD + 2 + tl_blk_par(h->level) + 1 || h->blen > tl_levels[h->level].max_blen))
			return false;
	}
	return true;
}

// ---- Blocks -------------------------------------------------------------------------------------------------------
void tl_blk_encode(const tl_blk_t *b, uint8_t level, uint8_t blen, uint8_t *out)
{
	unsigned par = tl_blk_par(level);
	unsigned k = (unsigned)blen - par;
	memset(out, 0, blen);
	out[0] = (uint8_t)((b->idx & 0x0F) | (b->burst4 << 4));
	out[1] = b->msg;
	out[2] = (uint8_t)((b->ptype & 0x0F) | (b->mflags << 4));
	out[3] = (uint8_t)(b->offset >> 16);
	out[4] = (uint8_t)(b->offset >> 8);
	out[5] = (uint8_t)b->offset;
	out[6] = (uint8_t)(b->total >> 16);
	out[7] = (uint8_t)(b->total >> 8);
	out[8] = (uint8_t)b->total;
	uint16_t dlen = b->dlen;
	if (dlen > tl_blk_cap(level, blen))
		dlen = tl_blk_cap(level, blen);
	memcpy(out + TL_BLK_HEAD, b->data, dlen);
	uint16_t crc = tl_crc16(out, TL_BLK_HEAD + dlen);
	out[TL_BLK_HEAD + dlen] = (uint8_t)(crc >> 8);
	out[TL_BLK_HEAD + dlen + 1] = (uint8_t)crc;
	tl_rs_encode(out, k, out + k, par);
}

bool tl_blk_decode(uint8_t *buf, uint8_t level, uint8_t blen, const uint8_t *bad, tl_blk_t *b)
{
	unsigned par = tl_blk_par(level);
	if (blen < TL_BLK_HEAD + 2 + par + 1)
		return false;
	if (!rs_fix(buf, blen, par, bad))
		return false;
	memset(b, 0, sizeof(*b));
	b->idx = buf[0] & 0x0F;
	b->burst4 = buf[0] >> 4;
	b->msg = buf[1];
	b->ptype = buf[2] & 0x0F;
	b->mflags = buf[2] >> 4;
	b->offset = ((uint32_t)buf[3] << 16) | ((uint32_t)buf[4] << 8) | buf[5];
	b->total = ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 8) | buf[8];
	if (b->offset >= b->total && !(b->total == 0 && b->offset == 0))
		return false;
	uint32_t left = b->total - b->offset;
	uint16_t cap = tl_blk_cap(level, blen);
	b->dlen = (uint16_t)(left < cap ? left : cap);
	uint16_t crc = tl_crc16(buf, TL_BLK_HEAD + b->dlen);
	if (buf[TL_BLK_HEAD + b->dlen] != (uint8_t)(crc >> 8) || buf[TL_BLK_HEAD + b->dlen + 1] != (uint8_t)crc)
		return false;
	b->data = buf + TL_BLK_HEAD;
	return true;
}

// ---- Air time -----------------------------------------------------------------------------------------------------
static uint32_t lora_us(uint8_t sf, uint32_t bw, unsigned n, unsigned pre)
{
	// Explicit header, CRC on, coding rate 4/5. Low data rate optimization when a symbol is over 16 ms
	uint32_t tsym_us = (uint32_t)(((uint64_t)1000000u << sf) / bw);
	unsigned ldro = tsym_us > 16000u ? 1 : 0;
	int num, den;
	uint32_t sym4;	// symbols x 4
	if (sf <= 6) {
		num = 8 * (int)n + 16 - 4 * sf + 20;
		den = 4 * sf;
		sym4 = (uint32_t)(pre * 4 + 25 + 32);	// pre + 6.25 + 8
	} else {
		num = 8 * (int)n + 16 - 4 * sf + 8 + 20;
		den = 4 * (sf - 2 * (int)ldro);
		sym4 = (uint32_t)(pre * 4 + 17 + 32);	// pre + 4.25 + 8
	}
	if (num > 0)
		sym4 += (uint32_t)(((num + den - 1) / den) * 5 * 4);
	return (uint32_t)(((uint64_t)sym4 * tsym_us) / 4);
}

uint32_t tl_airtime_us(uint8_t level, unsigned n, unsigned pre)
{
	const tl_level_t *l = &tl_levels[level < TL_L_COUNT ? level : 0];
	if (pre == 0)
		pre = l->preamble;
	switch (l->mod) {
	case TL_MOD_MANCH:
		return (uint32_t)(((uint64_t)(pre + 32 + 16 * n) * 1000000u) / l->rate);
	case TL_MOD_FSK:
		return (uint32_t)(((uint64_t)(pre + 32 + 8 * n) * 1000000u) / l->rate);
	default:
		return lora_us(l->sf, l->rate, n, pre);
	}
}

uint32_t tl_hdr_airtime_us(uint8_t calling)
{
	uint8_t mod = tl_levels[calling < TL_L_COUNT ? calling : 0].mod;
	// the header's preamble: the shared level's chips, a LoRa level's 8 symbols, an FSK level's own bits
	return tl_airtime_us(calling, TL_HDR_LEN, mod == TL_MOD_MANCH ? TL_HDR_PREAMBLE : mod == TL_MOD_LORA ? 8 : 0);
}

uint32_t tl_blocks_airtime_us(uint8_t level, unsigned nblk, unsigned blen)
{
	if (nblk == 0)
		return 0;
	// back to back, about 0.6 ms each to load and start the next
	return TL_GAP_US + nblk * (tl_airtime_us(level, blen, 0) + 600u);
}
