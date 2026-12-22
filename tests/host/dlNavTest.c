// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The debug link's navigation copy (core/debuglink/debuglink_nav.c, docs/spec/debuglink.md 3.31) on the navigation core
// and simulated NOR: INFO against the view, the whole track paged oldest first against the reader the screens use, a
// copy that carries on from its last place (new points only), places the track no longer holds (the ring come round,
// a trim, a clear, a place never had), a restart, the waypoints and courses paged by slot, a time span of the track
// deleted (FORGET) and a copy carrying on past it, and bad requests.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "board.h"
#include "navigate/navigate.h"
#include "navigate/nav_geo.h"
#include "storage/storage.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "sim/sim_flash.h"

static int failures, checks;

#define CHECK(cond)                                                                                                \
	do {                                                                                                       \
		checks++;                                                                                          \
		if (!(cond)) {                                                                                     \
			failures++;                                                                                \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                     \
		}                                                                                                  \
	} while (0)

void storage_lock(void) { }
void storage_unlock(void) { }
void storage_quick_lock(void) { }
void storage_quick_unlock(void) { }

static uint32_t now = 1000;
uint32_t hal_millis(void) { return now; }

// 8 sectors of the area's own and 4 of track (3 x 255 points held), as navigateTest's
#define NAV_ADDR	0x10000u
#define NAV_SECTORS	12u
#define FLASH_SIZE	(NAV_ADDR + NAV_SECTORS * 4096u)
static const hal_flash_map_t map = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0, .openfw_flash = 0x08000u, .openfw_end = 0x10000u,
	.navigate_addr = NAV_ADDR, .navigate_size = NAV_SECTORS * 4096u,
};
static const hal_flash_map_t no_area = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0, .openfw_flash = 0x08000u, .openfw_end = 0x10000u,
};
static band_t test_band = { .lo_hz = 10000000u, .hi_hz = 999999999u, .tx = true };
const board_t board = { .name = "dlnav-test", .bands = &test_band, .band_count = 1u, .flash = &sim_flash };

#define LAT0	-377870000	// Hamilton, New Zealand
#define LON0	1752790000

static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void p16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p16(p, (uint16_t)v); p16(p + 2, (uint16_t)(v >> 16)); }

static uint8_t out[DL_REPLY_MAX];

static size_t ask(const uint8_t *req, uint16_t len)
{
	memset(out, 0xEE, sizeof out);
	size_t n = debuglink_cmd_nav(req, len, out, sizeof out);
	CHECK(n >= 1 && n <= DL_REPLY_MAX);
	return n;
}

static nav_fix_t fix_at(int32_t east_m, int32_t north_m, uint16_t kmh)
{
	nav_fix_t f;
	nav_move(LAT0, LON0, east_m * 10, north_m * 10, &f.lat, &f.lon);
	f.alt_m = (int16_t)(40 + east_m / 100);
	f.speed_kmh = kmh;
	f.course = kmh == 0 ? NAV_COURSE_NONE : 90;
	f.time = 850000000u + now / 1000u;
	f.hdop10 = 9;
	f.sats = 10;
	f.mode = 3;
	return f;
}

static void feed(const nav_fix_t *f)
{
	now += 1000u;
	navigate_fix(f, now);
	navigate_poll(now);
}

// The GPS lock (10 s of good fixes), standing, then a walk east at 20 m a second: a point every 2 s
static int32_t east;
static void walk(uint32_t seconds)
{
	for (int i = 0; i < 11; i++) {
		nav_fix_t f = fix_at(east, 0, 0);
		feed(&f);
	}
	for (uint32_t s = 0; s < seconds; s++) {
		east += 20;
		nav_fix_t f = fix_at(east, 0, 72);
		feed(&f);
	}
}

// A minute without a fix: the lock is lost, and the next point starts a segment
static void quiet(void)
{
	for (int i = 0; i < 61; i++) {
		now += 1000u;
		navigate_fix(NULL, now);
		navigate_poll(now);
	}
}

static nav_view_t view(void)
{
	nav_view_t v;
	navigate_view(&v);
	return v;
}

static void fresh(const hal_flash_map_t *m)
{
	sim_flash_create(FLASH_SIZE, m);
	CHECK(storage_init());
	(void)navigate_init(now);
	east = 0;
}

// The track as the screens read it, oldest first
typedef struct {
	nav_point_t p[2048];
	uint32_t n;
} pts_t;

static bool keep(const nav_point_t *p, void *ctx)
{
	pts_t *k = ctx;
	if (k->n < 2048u)
		k->p[k->n++] = *p;
	return true;
}

static void track_now(pts_t *k)
{
	k->n = 0;
	(void)navigate_track_each(100000u, keep, k);
	for (uint32_t i = 0; i < k->n / 2; i++) {
		nav_point_t t = k->p[i];
		k->p[i] = k->p[k->n - 1 - i];
		k->p[k->n - 1 - i] = t;
	}
}

// A copy's side: TRACK after a place, max points (0: as many as fit). Appends to k; returns the reply's flags
typedef struct {
	uint32_t seq;
	uint16_t idx;
} place_t;

static uint8_t track_page(place_t *at, uint8_t max, pts_t *k, uint8_t *count)
{
	uint8_t req[8] = { DL_NAV_OP_TRACK };
	p32(&req[1], at->seq);
	p16(&req[5], at->idx);
	req[7] = max;
	size_t n = ask(req, sizeof req);
	CHECK(out[0] == DL_ST_OK && n == 9u + DL_NAV_PT_SIZE * out[2]);
	*count = out[2];
	for (uint8_t i = 0; i < out[2] && k->n < 2048u; i++) {
		const uint8_t *q = &out[9 + DL_NAV_PT_SIZE * i];
		nav_point_t p = { (int32_t)g32(&q[0]), (int32_t)g32(&q[4]), (int16_t)g16(&q[12]), g32(&q[8]), q[14] == 1 };
		CHECK(q[14] <= 1u);
		k->p[k->n++] = p;
	}
	at->seq = g32(&out[3]);
	at->idx = g16(&out[7]);
	return out[1];
}

// Every page until no more: the pages' count and whether the first said from the oldest
static uint32_t copy_all(place_t *at, pts_t *k, bool *first_from_oldest)
{
	uint32_t pages = 0;
	for (;;) {
		uint8_t count, flags = track_page(at, 0, k, &count);
		if (pages == 0)
			*first_from_oldest = (flags & DL_NAV_FROM_OLDEST) != 0;
		else
			CHECK((flags & DL_NAV_FROM_OLDEST) == 0);
		pages++;
		if ((flags & DL_NAV_MORE) == 0 || pages > 100)
			break;
		CHECK(count == (DL_REPLY_MAX - 9u) / DL_NAV_PT_SIZE);	// a full page before more
	}
	return pages;
}

static bool same(const pts_t *a, const pts_t *b)
{
	if (a->n != b->n)
		return false;
	for (uint32_t i = 0; i < a->n; i++) {
		const nav_point_t *x = &a->p[i], *y = &b->p[i];
		if (x->lat != y->lat || x->lon != y->lon || x->time != y->time || x->alt_m != y->alt_m ||
		    x->seg_start != y->seg_start)
			return false;
	}
	return true;
}

static void test_info(void)
{
	fresh(&map);
	uint8_t req[1] = { DL_NAV_OP_INFO };
	CHECK(ask(req, 1) == 79u);
	CHECK(out[0] == DL_ST_OK && out[1] == DL_NAV_VERSION);
	CHECK(out[2] == (DL_NAV_READY | DL_NAV_RECORDING));
	CHECK(g16(&out[3]) == 0 && out[5] == 0 && g32(&out[6]) == 0 && g32(&out[10]) == 3u * 255u);
	CHECK(g32(&out[14]) == DL_NAV_NONE && g32(&out[20]) == DL_NAV_NONE);	// an empty track
	CHECK(g32(&out[48]) == DL_NAV_NONE);	// no fix since start-up
	walk(300);
	nav_view_t v = view();
	CHECK(ask(req, 1) == 79u);
	CHECK(out[2] == (DL_NAV_READY | DL_NAV_FIX | DL_NAV_RECORDING | DL_NAV_LOCK | DL_NAV_MOVING));
	CHECK(g32(&out[6]) == v.points && v.points >= 140 && v.points <= 160);
	CHECK(g32(&out[14]) == 1u && g16(&out[18]) == 0);	// the first sector, its first slot
	nav_track_at_t o, nw;
	CHECK(navigate_track_ends(&o, &nw) && g32(&out[20]) == nw.seq && g16(&out[24]) == nw.idx);
	CHECK(nw.seq * 255u + nw.idx - 255u + 1u == v.points);	// sectors 1 and on, filled in order
	CHECK((int32_t)g32(&out[26]) == v.pos.lat && (int32_t)g32(&out[30]) == v.pos.lon);
	CHECK((int16_t)g16(&out[34]) == v.pos.alt_m && g32(&out[36]) == v.pos.time);
	CHECK(g16(&out[40]) == 72 && g16(&out[42]) == 90 && g16(&out[44]) == 9 && out[46] == 10 && out[47] == 3);
	CHECK(g32(&out[48]) == 0);	// the fix came this millisecond
	CHECK((int8_t)out[52] == nav_zone_q(NAV_UTC_NONE, v.pos.time) && (int8_t)out[52] >= 48);	// NZ: +12 or +13
	CHECK(g32(&out[53]) == v.trip.odo_m && g32(&out[57]) == v.trip.moving_s && g32(&out[61]) == v.trip.stopped_s);
	CHECK(g16(&out[65]) == v.trip.max_kmh && (int16_t)g16(&out[67]) == v.trip.alt_max);
	CHECK((int16_t)g16(&out[69]) == v.trip.alt_min && g32(&out[71]) == v.trip.ascent_m);
	CHECK(g32(&out[75]) == v.trip.descent_m);
	// A minute later without a fix: the last one is stale, still reported with its age
	quiet();
	CHECK(ask(req, 1) == 79u);
	CHECK((out[2] & (DL_NAV_FIX | DL_NAV_LOCK | DL_NAV_MOVING)) == 0 && g32(&out[48]) == 61000u);
	CHECK(sim_flash_violations() == 0);
}

static void test_track(void)
{
	fresh(&map);
	pts_t *want = calloc(1, sizeof *want), *got = calloc(1, sizeof *got);
	// Two segments: a walk, a minute without a fix, another walk
	walk(200);
	quiet();
	walk(200);
	track_now(want);
	CHECK(want->n >= 190 && want->n <= 210);
	CHECK(want->p[0].seg_start);
	uint32_t segs = 0;
	for (uint32_t i = 0; i < want->n; i++)
		segs += want->p[i].seg_start ? 1u : 0u;
	CHECK(segs == 2);
	// The whole track from nothing: oldest first, the same points, the last place the newest's
	place_t at = { DL_NAV_NONE, 0xFFFFu };
	bool first_from_oldest = false;
	got->n = 0;
	uint32_t pages = copy_all(&at, got, &first_from_oldest);
	CHECK(first_from_oldest && pages == (want->n + 66u) / 67u);
	CHECK(same(got, want));
	nav_track_at_t o, nw;
	CHECK(navigate_track_ends(&o, &nw) && at.seq == nw.seq && at.idx == nw.idx);
	// Asked again: nothing new, the place kept
	uint8_t count, flags = track_page(&at, 0, got, &count);
	CHECK(count == 0 && flags == 0 && at.seq == nw.seq && at.idx == nw.idx);
	// More walking: only the new points, carrying on from the place
	walk(100);
	track_now(want);
	uint32_t before = got->n;
	CHECK(copy_all(&at, got, &first_from_oldest) == 1 && !first_from_oldest);
	CHECK(got->n > before && same(got, want));
	// A few at a time: max is kept, and the pages join up
	pts_t *small = calloc(1, sizeof *small);
	place_t at2 = { DL_NAV_NONE, 0xFFFFu };
	for (int i = 0; i < 1000; i++) {
		flags = track_page(&at2, 7, small, &count);
		CHECK(count == 7 || (flags & DL_NAV_MORE) == 0);
		if ((flags & DL_NAV_MORE) == 0)
			break;
	}
	CHECK(same(small, want));
	// More than a reply holds: as many as fit
	small->n = 0;
	place_t mid = { DL_NAV_NONE, 0xFFFFu };
	(void)track_page(&mid, 200, small, &count);
	CHECK(count == 67);
	// A restart keeps every place: asking after the 60th point gives the rest
	CHECK(navigate_init(now));
	mid.seq = DL_NAV_NONE;
	mid.idx = 0xFFFFu;
	small->n = 0;
	(void)track_page(&mid, 60, small, &count);
	CHECK(count == 60);
	small->n = 0;
	(void)copy_all(&mid, small, &first_from_oldest);
	CHECK(!first_from_oldest && small->n == want->n - 60u && small->p[0].time == want->p[60].time);
	// A place the track never had: from the oldest
	CHECK(navigate_track_ends(&o, &nw) && nw.idx < 254u);
	place_t odd = { nw.seq + 40u, 3 };
	small->n = 0;
	flags = track_page(&odd, 0, small, &count);
	CHECK((flags & DL_NAV_FROM_OLDEST) && count == 67 && small->p[0].time == want->p[0].time);
	odd.seq = nw.seq;
	odd.idx = (uint16_t)(nw.idx + 1u);	// past the newest point, in the sector being filled
	small->n = 0;
	CHECK((track_page(&odd, 0, small, &count) & DL_NAV_FROM_OLDEST) && small->p[0].time == want->p[0].time);
	// The ring comes round: the copy's old place is gone, so it starts again at the oldest point the radio holds
	place_t old = { 1, 10 };
	walk(2000);
	nav_point_t first;
	CHECK(navigate_track_oldest(&first));
	small->n = 0;
	flags = track_page(&old, 0, small, &count);
	CHECK((flags & DL_NAV_FROM_OLDEST) && count == 67 && small->p[0].time == first.time);
	track_now(want);
	small->n = 0;
	place_t none = { DL_NAV_NONE, 0xFFFFu };
	(void)copy_all(&none, small, &first_from_oldest);
	CHECK(same(small, want) && want->n > 3u * 255u);	// the full sectors and the one filling
	// A trim: the oldest quarter (a sector) goes; a place in it is gone
	CHECK(navigate_track_ends(&o, &nw));
	place_t in_oldest = { o.seq, 100 };
	CHECK(navigate_track_trim());
	navigate_poll(now);
	CHECK(navigate_track_oldest(&first));
	small->n = 0;
	flags = track_page(&in_oldest, 0, small, &count);
	CHECK((flags & DL_NAV_FROM_OLDEST) && small->p[0].time == first.time);
	// A clear: nothing left, the place answered as none; the new track's points come from nothing
	place_t last = { nw.seq, nw.idx };
	navigate_track_clear();
	navigate_poll(now);
	small->n = 0;
	flags = track_page(&last, 0, small, &count);
	CHECK(flags == DL_NAV_FROM_OLDEST && count == 0 && last.seq == DL_NAV_NONE && last.idx == 0xFFFFu);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_INFO }, 1) == 79u && g32(&out[14]) == DL_NAV_NONE);
	walk(30);
	track_now(want);
	small->n = 0;
	(void)copy_all(&last, small, &first_from_oldest);
	CHECK(first_from_oldest && want->n > 0 && same(small, want));
	CHECK(sim_flash_violations() == 0);
	free(want);
	free(got);
	free(small);
}

typedef struct {
	nav_wpt_t w[600];
	uint32_t n;
} wpts_t;

static bool keep_wpt(const nav_wpt_t *w, void *ctx)
{
	wpts_t *k = ctx;
	if (k->n < 600u)
		k->w[k->n++] = *w;
	return true;
}

static void test_waypoints(void)
{
	fresh(&map);
	// 100 waypoints with names of every length, a few with a symbol byte set, then a few deleted
	walk(20);
	for (int i = 0; i < 100; i++) {
		char name[NAV_NAME_LEN + 1];
		snprintf(name, sizeof name, "%.*s", 1 + i % NAV_NAME_LEN, "ABCDEFGHIJ");
		int32_t lat, lon;
		nav_move(LAT0, LON0, i * 1000, -i * 500, &lat, &lon);
		uint8_t sym = i % 10 == 3 ? 1u : i % 10 == 4 ? 2u : NAV_SYM_NONE;	// a symbol byte is copied as stored
		CHECK(navigate_mark_sym(false, lat, lon, name, sym) != 0);
		navigate_poll(now);
	}
	CHECK(navigate_wpt_delete(5));
	navigate_poll(now);
	CHECK(navigate_wpt_delete(50));
	navigate_poll(now);
	wpts_t *want = calloc(1, sizeof *want);
	(void)navigate_wpt_each(keep_wpt, want);
	CHECK(want->n == 98);
	// Paged by slot: every one once, as stored
	uint32_t got = 0, pages = 0;
	uint16_t slot = 0;
	do {
		uint8_t req[3] = { DL_NAV_OP_WPTS };
		p16(&req[1], slot);
		size_t n = ask(req, sizeof req);
		CHECK(out[0] == DL_ST_OK);
		size_t at = 4;
		for (uint8_t i = 0; i < out[3]; i++) {
			const uint8_t *q = &out[at];
			uint8_t len = q[17];
			CHECK(len >= 1 && len <= NAV_NAME_LEN);
			bool found = false;
			for (uint32_t j = 0; j < want->n; j++) {
				const nav_wpt_t *w = &want->w[j];
				if (w->number != g16(&q[0]))
					continue;
				found = w->symbol == q[2] && w->lat == (int32_t)g32(&q[3]) && w->lon == (int32_t)g32(&q[7]) &&
					w->alt_m == (int16_t)g16(&q[11]) && w->time == g32(&q[13]) &&
					strlen(w->name) == len && memcmp(w->name, &q[18], len) == 0;
			}
			CHECK(found);
			got++;
			at += 18u + len;
		}
		CHECK(n == at);
		slot = g16(&out[1]);
		pages++;
	} while (slot != DL_NAV_SLOT_END && pages < 50);
	CHECK(got == 98 && pages == 3);
	// A slot past every waypoint: none, and the end
	uint8_t req[3] = { DL_NAV_OP_WPTS, 0xF0, 0x01 };
	CHECK(ask(req, 3) == 4u && out[0] == DL_ST_OK && g16(&out[1]) == DL_NAV_SLOT_END && out[3] == 0);
	// Courses: 12 of every point (the longest records), paged by slot
	for (uint16_t c = 0; c < 12; c++) {
		nav_course_t k;
		memset(&k, 0, sizeof k);
		snprintf(k.name, sizeof k.name, "ROUTE%u", c + 1u);
		k.count = NAV_COURSE_POINTS;
		for (uint8_t i = 0; i < NAV_COURSE_POINTS; i++)
			k.points[i] = want->w[(c + i) % want->n].number;
		CHECK(navigate_course_save(&k) == c + 1u);
		navigate_poll(now);
	}
	uint32_t courses = 0;
	pages = 0;
	slot = 0;
	do {
		uint8_t rq[3] = { DL_NAV_OP_COURSES };
		p16(&rq[1], slot);
		size_t n = ask(rq, sizeof rq);
		CHECK(out[0] == DL_ST_OK);
		size_t at = 4;
		for (uint8_t i = 0; i < out[3]; i++) {
			const uint8_t *q = &out[at];
			uint8_t len = q[2], cnt = q[3 + len];
			nav_course_t k;
			CHECK(navigate_course_find(g16(&q[0]), &k));
			CHECK(strlen(k.name) == len && memcmp(k.name, &q[3], len) == 0 && cnt == k.count);
			for (uint8_t j = 0; j < cnt; j++)
				CHECK(g16(&q[4 + len + 2 * j]) == k.points[j]);
			courses++;
			at += 4u + len + 2u * cnt;
		}
		CHECK(n == at);
		slot = g16(&out[1]);
		pages++;
	} while (slot != DL_NAV_SLOT_END && pages < 50);
	CHECK(courses == 12 && pages == 2);
	free(want);
}

// FORGET: the track's points from a time up to another deleted (both 0: only how the deletes stand). The status,
// with those waiting and done
static uint8_t forget(uint32_t from, uint32_t to, uint8_t *waiting, uint16_t *done)
{
	uint8_t req[9] = { DL_NAV_OP_FORGET };
	p32(&req[1], from);
	p32(&req[5], to);
	size_t n = ask(req, sizeof req);
	CHECK(n == (out[0] == DL_ST_OK ? 4u : 1u));
	*waiting = out[1];
	*done = g16(&out[2]);
	return out[0];
}

// The housekeeping task's passes until no delete waits: how many are done
static uint16_t forgets_run(void)
{
	uint8_t waiting = 1;
	uint16_t done = 0;
	for (int i = 0; i < 100 && waiting != 0; i++) {
		now += 100u;
		navigate_poll(now);
		CHECK(forget(0, 0, &waiting, &done) == DL_ST_OK);
	}
	return done;
}

static void test_forget(void)
{
	fresh(&map);
	pts_t *want = calloc(1, sizeof *want), *left = calloc(1, sizeof *left), *got = calloc(1, sizeof *got);
	static place_t at[2048];
	// Two walks, and a copy of them a point a page: each point's place
	walk(300);
	quiet();
	walk(400);
	track_now(want);
	CHECK(want->n > 300 && want->n < 400);	// into the second sector
	place_t p = { DL_NAV_NONE, 0xFFFFu };
	uint8_t count, flags;
	for (uint32_t i = 0; i < want->n; i++) {
		(void)track_page(&p, 1, got, &count);
		CHECK(count == 1);
		at[i] = p;
	}
	CHECK(same(got, want));
	const uint32_t n = want->n, a = 40, b = 290;	// the span: points 40 to 289, the first sector's end with them
	uint8_t waiting = 9;
	uint16_t done = 9;
	CHECK(forget(0, 0, &waiting, &done) == DL_ST_OK && waiting == 0 && done == 0);
	// Not a span: its end at or before its start, a request too short
	CHECK(forget(want->p[a].time, want->p[a].time, &waiting, &done) == DL_ST_BAD_ARG);
	CHECK(forget(want->p[b].time, want->p[a].time, &waiting, &done) == DL_ST_BAD_ARG);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_FORGET, 1, 0, 0, 0, 2, 0, 0 }, 8) == 1 && out[0] == DL_ST_BAD_ARG);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_FORGET }, 1) == 1 && out[0] == DL_ST_BAD_ARG);
	// Queued, and done by the housekeeping task
	CHECK(forget(want->p[a].time, want->p[b].time, &waiting, &done) == DL_ST_OK && waiting == 1 && done == 0);
	track_now(left);
	CHECK(left->n == n);	// not by the request itself
	CHECK(forgets_run() == 1);
	// The screens' reader and a copy from nothing give the same: the span gone, the point after it a segment's first
	track_now(left);
	CHECK(left->n == n - (b - a) && left->p[a].time == want->p[b].time && left->p[a].seg_start &&
	      !want->p[b].seg_start && left->p[a - 1].time == want->p[a - 1].time);
	place_t none = { DL_NAV_NONE, 0xFFFFu };
	bool first_from_oldest;
	got->n = 0;
	(void)copy_all(&none, got, &first_from_oldest);
	CHECK(first_from_oldest && same(got, left));
	nav_track_at_t o, nw;
	CHECK(navigate_track_ends(&o, &nw) && none.seq == nw.seq && none.idx == nw.idx);
	// A copy that had the last point before the span, one in it, its last: each goes on after it, the same way
	static const uint32_t from[] = { 39, 40, 150, 289 };
	for (uint32_t i = 0; i < 4; i++) {
		p = at[from[i]];
		got->n = 0;
		(void)copy_all(&p, got, &first_from_oldest);
		CHECK(!first_from_oldest && got->n == n - b && got->p[0].time == want->p[b].time && got->p[0].seg_start &&
		      p.seq == nw.seq && p.idx == nw.idx);
	}
	// The newest ten deleted. A copy that had them: nothing new. One that hadn't: nothing either, no more to come,
	// and its place the newest slot's, as INFO has it, so it doesn't ask again
	CHECK(forget(want->p[n - 10u].time, want->p[n - 1u].time + 1u, &waiting, &done) == DL_ST_OK && waiting == 1);
	CHECK(forgets_run() == 2);
	p = at[n - 1u];
	got->n = 0;
	flags = track_page(&p, 0, got, &count);
	CHECK(count == 0 && flags == 0 && p.seq == at[n - 1u].seq && p.idx == at[n - 1u].idx);
	p = at[n - 11u];
	flags = track_page(&p, 0, got, &count);
	CHECK(count == 0 && flags == 0 && p.seq == at[n - 1u].seq && p.idx == at[n - 1u].idx);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_INFO }, 1) == 79u && g32(&out[20]) == p.seq && g16(&out[24]) == p.idx);
	p = at[n - 30u];	// some left, then the deleted ones: given, and no more to come
	flags = track_page(&p, 0, got, &count);
	CHECK(count == 19 && flags == 0 && p.seq == at[n - 1u].seq && p.idx == at[n - 1u].idx);
	// A page that ends just before deleted points says more may come; the next brings none and ends it
	p = at[n - 30u];
	flags = track_page(&p, 19, got, &count);
	CHECK(count == 19 && flags == DL_NAV_MORE && p.seq == at[n - 11u].seq && p.idx == at[n - 11u].idx);
	flags = track_page(&p, 19, got, &count);
	CHECK(count == 0 && flags == 0 && p.seq == at[n - 1u].seq && p.idx == at[n - 1u].idx);
	// As many wait as may; one more is busy until one is done
	for (uint8_t i = 0; i < NAV_FORGET_MAX; i++)
		CHECK(forget(1u + i, 2u + i, &waiting, &done) == DL_ST_OK && waiting == i + 1u && done == 2);
	CHECK(forget(1, 2, &waiting, &done) == DL_ST_BUSY);
	now += 100u;
	navigate_poll(now);
	CHECK(forget(1, 2, &waiting, &done) == DL_ST_OK && waiting == NAV_FORGET_MAX && done == 3);
	CHECK(forgets_run() == 3u + NAV_FORGET_MAX);
	track_now(left);
	CHECK(left->n == n - (b - a) - 10u && sim_flash_violations() == 0);
	// A write that fails (a worn sector): the delete ends uncounted with its points still there, and no other is
	// taken: unavailable, which tells a host not to ask again and again as it does while busy
	CHECK(forget(0, 0, &waiting, &done) == DL_ST_OK && waiting == 0);
	const uint16_t was = done;
	CHECK(forget(want->p[0].time, want->p[5].time, &waiting, &done) == DL_ST_OK && waiting == 1 && done == was);
	sim_flash_bad_range(NAV_ADDR, NAV_SECTORS * 4096u);
	for (int i = 0; i < 20; i++) {
		now += 100u;
		navigate_poll(now);
	}
	sim_flash_bad_range(0, 0);
	CHECK(forget(0, 0, &waiting, &done) == DL_ST_OK && waiting == 0 && done == was);
	CHECK(forget(1, 2, &waiting, &done) == DL_ST_UNAVAILABLE);
	track_now(got);
	CHECK(got->n == left->n && view().last_error == NAV_ERR_STORE);
	// Without the navigation area: unavailable
	fresh(&no_area);
	CHECK(forget(1, 2, &waiting, &done) == DL_ST_UNAVAILABLE);
	free(want);
	free(left);
	free(got);
}

static void test_bad(void)
{
	fresh(&map);
	CHECK(ask(NULL, 0) == 1 && out[0] == DL_ST_BAD_ARG);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_INFO, 0 }, 2) == 1 && out[0] == DL_ST_BAD_ARG);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_TRACK, 0, 0, 0, 0, 0, 0 }, 7) == 1 && out[0] == DL_ST_BAD_ARG);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_WPTS, 0 }, 2) == 1 && out[0] == DL_ST_BAD_ARG);
	CHECK(ask((const uint8_t[]){ 9 }, 1) == 1 && out[0] == DL_ST_BAD_ARG);
	// A reply buffer too small for a single record
	uint8_t small[40];
	CHECK(debuglink_cmd_nav((const uint8_t[]){ DL_NAV_OP_COURSES, 0, 0 }, 3, small, sizeof small) == 1 &&
	      small[0] == DL_ST_BAD_ARG);
	// No navigation area: INFO says so, the rest is unavailable
	fresh(&no_area);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_INFO }, 1) == 79u && out[0] == DL_ST_OK && (out[2] & DL_NAV_READY) == 0);
	CHECK(ask((const uint8_t[]){ DL_NAV_OP_TRACK, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 }, 8) == 1 &&
	      out[0] == DL_ST_UNAVAILABLE);
}

int main(void)
{
	test_info();
	test_track();
	test_waypoints();
	test_forget();
	test_bad();
	sim_flash_free();
	printf("dlNavTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
