// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// The built-in basemap's readers (basemap.h, docs/spec/navigate.md 7). The blob is little-endian and read a byte at a
// time (its fields fall on any address): a 64-byte header, then the lines (chunks of up to 255 vertices, each with its
// box, short lines several to a chunk, the deltas in Exp-Golomb codes), the named points and the spot heights.
#include "config.h"
#if CONFIG_NAV_BASEMAP
#include "navigate/basemap.h"

#define BM_MAGIC	0x4D424E54u	// "TNBM"
#define BM_VERSION	3u
#define BM_HEADER	64u
#define BM_CHUNK_HDR	16u
#define BM_POINT_HDR	5u
#define BM_SPOT_REC	3u	// a spot height's bytes after its latitude's varint

static uint16_t g16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t g32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool basemap_ok(void)
{
	const uint8_t *h = nav_basemap;
	if (nav_basemap_size < BM_HEADER || g32(h) != BM_MAGIC || h[4] != BM_VERSION || g16(h + 6) != BM_HEADER ||
	    g16(h + 16) == 0)
		return false;
	uint32_t lo = g32(h + 28), ll = g32(h + 32), po = g32(h + 36), pl = g32(h + 40), se = g32(h + 44), so = g32(h + 60);
	if (lo < BM_HEADER || lo + ll > nav_basemap_size || po < BM_HEADER || po + pl > nav_basemap_size)
		return false;
	return (h[5] & 2u) == 0 || (so >= po + pl && so + 4u <= se && se <= nav_basemap_size);
}

// The origin and the step, and a box in steps from the origin (a step wider all round: a vertex on the edge counts)
typedef struct {
	int32_t lat, lon, unit;
	int32_t la0, lo0, la1, lo1;
} frame_t;

// a / b rounded down, for a difference of two coordinates: more than 32 bits hold when the view is half a world from
// the map (a heard station's position can put it anywhere), so it is worked out in 64 and kept within 32
static int32_t floor_div(int64_t a, int32_t b)
{
	int64_t q = a >= 0 ? a / b : -((-a + b - 1) / b);
	return q > INT32_MAX - 2 ? INT32_MAX - 2 : q < INT32_MIN + 2 ? INT32_MIN + 2 : (int32_t)q;
}

static void frame(const bm_box_t *box, frame_t *f)
{
	const uint8_t *h = nav_basemap;
	f->lat = (int32_t)g32(h + 8);
	f->lon = (int32_t)g32(h + 12);
	f->unit = g16(h + 16);
	f->la0 = floor_div((int64_t)box->lat0 - f->lat, f->unit) - 1;
	f->lo0 = floor_div((int64_t)box->lon0 - f->lon, f->unit) - 1;
	f->la1 = floor_div((int64_t)box->lat1 - f->lat, f->unit) + 1;
	f->lo1 = floor_div((int64_t)box->lon1 - f->lon, f->unit) + 1;
}

// A chunk's deltas: Exp-Golomb codes, high bits first
typedef struct {
	const uint8_t *p, *end;
	uint8_t byte, left;	// the byte being read and its bits not yet read
} bits_t;

// The next bit, or -1 past the end
static int bit(bits_t *b)
{
	if (b->left == 0) {
		if (b->p >= b->end)
			return -1;
		b->byte = *b->p++;
		b->left = 8;
	}
	b->left--;
	return (b->byte >> b->left) & 1;
}

// A zig-zag Exp-Golomb code of order k: false at the end, in the last byte's padding (only 0 bits, which no code ends
// in), or on a code cut short
static bool eg(bits_t *b, uint8_t k, int32_t *out)
{
	unsigned z = 0;
	int c;
	while ((c = bit(b)) == 0)
		if (++z > 24u)
			return false;
	uint32_t w = 1;
	for (unsigned i = c < 0 ? 0 : z + k; i != 0; i--) {
		if ((c = bit(b)) < 0)
			return false;
		w = (w << 1) | (uint32_t)c;
	}
	if (c < 0)
		return false;
	uint32_t v = w - (1u << k);
	*out = (int32_t)(v >> 1) ^ -(int32_t)(v & 1u);
	return true;
}

// A plain varint, not past end
static int32_t zz_u(const uint8_t **pp, const uint8_t *end)
{
	const uint8_t *p = *pp;
	uint32_t v = 0;
	for (unsigned sh = 0; p < end && sh <= 28u; sh += 7u) {
		uint8_t b = *p++;
		v |= (uint32_t)(b & 0x7Fu) << sh;
		if ((b & 0x80u) == 0)
			break;
	}
	*pp = p;
	return (int32_t)v;
}

void basemap_lines(const bm_box_t *box, uint8_t max_cls, uint8_t kinds, bm_vertex_fn fn, void *ctx)
{
	if (!basemap_ok())
		return;
	frame_t f;
	frame(box, &f);
	const uint8_t *p = nav_basemap + g32(nav_basemap + 28), *end = p + g32(nav_basemap + 32);
	while ((uint32_t)(end - p) >= BM_CHUNK_HDR) {
		uint8_t kc = p[0];
		const uint8_t *q = p + BM_CHUNK_HDR, *next = q + g16(p + 2);
		if (next > end || (kc >> 4) > max_cls)
			return;	// damaged, or the finer classes from here on
		uint8_t kind = (uint8_t)(kc & 0x0Fu);
		if (kind < 8u && ((kinds >> kind) & 1u) && g16(p + 8) >= f.la0 && g16(p + 4) <= f.la1 &&
		    g16(p + 10) >= f.lo0 && g16(p + 6) <= f.lo1) {
			int32_t la = g16(p + 12), lo = g16(p + 14);
			if (!fn(kind, true, f.lat + la * f.unit, f.lon + lo * f.unit, ctx))
				return;
			// a 0, 0 pair lifts the pen: the pair after it moves to the start of the chunk's next line
			bool up = false;
			bits_t b = { q, next, 0, 0 };
			uint8_t k = (uint8_t)(p[1] & 7u);
			int32_t dla, dlo;
			while (eg(&b, k, &dla) && eg(&b, k, &dlo)) {
				if (!up && dla == 0 && dlo == 0) {
					up = true;
					continue;
				}
				la += dla;
				lo += dlo;
				if (!fn(kind, up, f.lat + la * f.unit, f.lon + lo * f.unit, ctx))
					return;
				up = false;
			}
		}
		p = next;
	}
}

// The spot heights of a class (its list at p, n of them) in the box, by latitude
static bool spots(const uint8_t *p, const uint8_t *end, uint16_t n, uint8_t cls, const frame_t *f, bm_point_fn fn,
		  void *ctx)
{
	int32_t la = 0;
	bm_point_t pt = { BM_SPOT, cls, 0, 0, 0, "" };
	for (uint16_t i = 0; i < n && p < end; i++) {
		la += zz_u(&p, end);
		if ((uint32_t)(end - p) < BM_SPOT_REC)
			return false;
		uint32_t v = p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
		p += BM_SPOT_REC;
		if (la > f->la1)
			return true;	// by latitude: the rest are further north
		int32_t lo = (int32_t)(v & 0x7FFFu);
		if (la < f->la0 || lo < f->lo0 || lo > f->lo1)
			continue;
		pt.lat = f->lat + la * f->unit;
		pt.lon = f->lon + lo * f->unit;
		pt.height = (uint16_t)((v >> 15) * 10u);
		if (!fn(&pt, ctx))
			return false;
	}
	return true;
}

// Where a class's spot heights start: the class 2 list, then the class 3
static const uint8_t *spots_skip(const uint8_t *p, const uint8_t *end, uint16_t n)
{
	for (uint16_t i = 0; i < n && p < end; i++) {
		(void)zz_u(&p, end);
		p += BM_SPOT_REC;
	}
	return p;
}

void basemap_points(const bm_box_t *box, uint8_t max_cls, bm_point_fn fn, void *ctx)
{
	if (!basemap_ok())
		return;
	frame_t f;
	frame(box, &f);
	const uint8_t *p = nav_basemap + g32(nav_basemap + 36), *end = p + g32(nav_basemap + 40);
	while ((uint32_t)(end - p) >= BM_POINT_HDR) {
		bm_point_t pt;
		pt.kind = (uint8_t)(p[0] & 0x0Fu);
		pt.cls = (uint8_t)(p[0] >> 4);
		if (pt.cls > max_cls)
			break;	// by class: the rest are finer
		int32_t la = g16(p + 1), lo = g16(p + 3);
		const uint8_t *q = p + BM_POINT_HDR;
		pt.height = 0;
		if (pt.kind == BM_PEAK) {
			if (end - q < 2)
				return;
			pt.height = g16(q);
			q += 2;
		}
		pt.name = (const char *)q;
		while (q < end && *q != 0)
			q++;
		if (q >= end)
			return;	// no terminator: damaged
		q++;
		if (la >= f.la0 && la <= f.la1 && lo >= f.lo0 && lo <= f.lo1) {
			pt.lat = f.lat + la * f.unit;
			pt.lon = f.lon + lo * f.unit;
			if (!fn(&pt, ctx))
				return;
		}
		p = q;
	}
	// The spot heights after the named points: they take what room is left
	if ((nav_basemap[5] & 2u) == 0 || max_cls < 2)
		return;
	const uint8_t *s = nav_basemap + g32(nav_basemap + 60), *se = nav_basemap + g32(nav_basemap + 44);
	uint16_t n2 = g16(s), n3 = g16(s + 2);
	s += 4;
	if (!spots(s, se, n2, 2, &f, fn, ctx) || max_cls < 3)
		return;
	(void)spots(spots_skip(s, se, n2), se, n3, 3, &f, fn, ctx);
}

#endif
