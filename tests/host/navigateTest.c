// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The navigation core (core/navigate, docs/spec/navigate.md) on simulated NOR: the geometry, the track log (segments,
// the ring coming round, a clear, a restart, a time span of it deleted), the trip computer, waypoints (marks, renames,
// deletes, the slots compacted when full) and power cuts in the middle of a write.
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "board.h"
#include "navigate/navigate.h"
#include "navigate/nav_geo.h"
#include "navigate/nav_nz.h"
#include "storage/storage.h"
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

// The settings ring and journal the storage layer needs, then the navigation area: 8 sectors of its own and 4 of
// track (3 x 255 points held)
#define NAV_ADDR	0x10000u
#define NAV_SECTORS	12u
#define FLASH_SIZE	(NAV_ADDR + NAV_SECTORS * 4096u)
static const hal_flash_map_t map = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0, .openfw_flash = 0x08000u, .openfw_end = 0x10000u,
	.navigate_addr = NAV_ADDR, .navigate_size = NAV_SECTORS * 4096u,
};
// A larger area, with room for the APRS log: 40 sectors, 4 of them the log's (an eighth of the rest)
#define NAV_SECTORS_APRS	40u
static const hal_flash_map_t map_aprs = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0, .openfw_flash = 0x08000u, .openfw_end = 0x10000u,
	.navigate_addr = NAV_ADDR, .navigate_size = NAV_SECTORS_APRS * 4096u,
};
static band_t test_band = { .lo_hz = 10000000u, .hi_hz = 999999999u, .tx = true };
const board_t board = { .name = "navigate-test", .bands = &test_band, .band_count = 1u, .flash = &sim_flash };

// Christchurch, New Zealand, and how far 1e-7 degree goes there
#define LAT0	-435321000
#define LON0	1726362000

static uint32_t now = 1000;

static nav_fix_t fix_at(int32_t east_m, int32_t north_m, uint16_t kmh, uint16_t course)
{
	nav_fix_t f;
	nav_move(LAT0, LON0, east_m * 10, north_m * 10, &f.lat, &f.lon);
	f.alt_m = 20;
	f.speed_kmh = kmh;
	f.course = kmh == 0 ? NAV_COURSE_NONE : course;
	f.time = 850000000u + now / 1000u;
	f.hdop10 = 9;	// a good open-sky fix: the track log's lock comes 10 s after the first
	f.sats = 10;
	f.mode = 3;
	return f;
}

// A fix a second (and the poll), as the housekeeping task gives them
static void feed(const nav_fix_t *f)
{
	now += 1000u;
	navigate_fix(f, now);
	navigate_poll(now);
}

// Standing at a place for 11 s: the track log's lock (10 s of good fixes running) and its point there
static void lock_at(int32_t east_m, int32_t north_m)
{
	for (int i = 0; i < 11; i++) {
		nav_fix_t f = fix_at(east_m, north_m, 0, 0);
		feed(&f);
	}
}

static void quiet(uint32_t seconds)
{
	for (uint32_t i = 0; i < seconds; i++) {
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

static bool count_pt(const nav_point_t *p, void *ctx)
{
	(void)p;
	(*(uint32_t *)ctx)++;
	return true;
}

static uint32_t points(void)
{
	uint32_t n = 0;
	(void)navigate_track_each(100000u, count_pt, &n);
	return n;
}

typedef struct {
	nav_point_t pts[1024];
	uint32_t n;
} pts_t;

static bool keep_pt(const nav_point_t *p, void *ctx)
{
	pts_t *k = ctx;
	if (k->n < 1024u)
		k->pts[k->n++] = *p;
	return true;
}

static void test_geo(void)
{
	int32_t lat, lon;
	// a degree of latitude is 111.195 km on the sphere
	CHECK(nav_distance_m(LAT0, LON0, LAT0 + 10000000, LON0) >= 111190u &&
	      nav_distance_m(LAT0, LON0, LAT0 + 10000000, LON0) <= 111200u);
	CHECK(nav_bearing(LAT0, LON0, LAT0 + 1000000, LON0) == 0);
	CHECK(nav_bearing(LAT0, LON0, LAT0 - 1000000, LON0) == 180);
	CHECK(nav_bearing(LAT0, LON0, LAT0, LON0 + 1000000) == 90);
	CHECK(nav_bearing(LAT0, LON0, LAT0, LON0 - 1000000) == 270);
	// a degree of longitude at 43.5 S is cos(43.5) of that: 80.65 km
	uint32_t d = nav_distance_m(LAT0, LON0, LAT0, LON0 + 10000000);
	CHECK(d >= 80500u && d <= 80800u);
	// a step there and back
	nav_move(LAT0, LON0, 12340, -5670, &lat, &lon);
	int32_t e, n;
	nav_offset_dm(LAT0, LON0, lat, lon, &e, &n);
	CHECK(abs(e - 12340) <= 2 && abs(n + 5670) <= 2);
	CHECK(nav_distance_m(LAT0, LON0, lat, lon) == 1358u);	// sqrt(1234^2 + 567^2)
	// north-east at 45 degrees, and across the 180th meridian the short way
	nav_move(LAT0, LON0, 10000, 10000, &lat, &lon);
	CHECK(nav_bearing(LAT0, LON0, lat, lon) == 45);
	CHECK(nav_distance_m(0, 1799990000, 0, -1799990000) < 2300u);
	CHECK(nav_bearing(0, 1799990000, 0, -1799990000) == 90);
	CHECK(nav_isqrt64(1000000000000ull) == 1000000u);
	CHECK(nav_cos_q14(60) == 8192 && nav_sin_q14(30) == 8192 && nav_cos_q14(180) == -16384);
}

// A start: the track log is on at every one (Record tracks)
static bool restart(void)
{
	return navigate_init(now) && view().log_on;
}

static void fresh(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	CHECK(restart());
}

static void test_track(void)
{
	fresh();
	nav_view_t v = view();
	CHECK(v.ready && v.points == 0 && v.wpt_count == 0 && v.log_on && !v.fix);
	CHECK(v.capacity == 3u * 255u);
	// Walking east at 1 m/s (4 km/h) for 300 s: a point every 15 m or so, the first one a segment start
	for (int32_t s = 0; s < 300; s++) {
		nav_fix_t f = fix_at(s, 0, 4, 90);
		feed(&f);
	}
	v = view();
	CHECK(v.fix && v.moving);
	CHECK(v.points >= 18 && v.points <= 21);
	CHECK(points() == v.points);
	CHECK(v.trip.odo_m >= 290 && v.trip.odo_m <= 300);
	CHECK(v.trip.moving_s >= 297 && v.trip.moving_s <= 300 && v.trip.stopped_s == 0);
	CHECK(v.trip.max_kmh == 4 && v.trip.alt_max == 20 && v.trip.alt_min == 20);
	pts_t *k = calloc(1, sizeof *k);
	(void)navigate_track_each(1024u, keep_pt, k);
	CHECK(k->n == v.points && k->pts[k->n - 1].seg_start && !k->pts[0].seg_start);
	int32_t e, n;
	nav_offset_dm(LAT0, LON0, k->pts[0].lat, k->pts[0].lon, &e, &n);
	CHECK(e > 2700 && e < 3000);	// the newest first: near 285-299 m east
	nav_point_t first;
	CHECK(navigate_track_oldest(&first) && first.seg_start && first.lat == k->pts[k->n - 1].lat);
	// Standing still with the GPS wandering a few meters: after the point where the walk ended, nothing more is
	// logged, and the odometer doesn't move
	for (int32_t s = 0; s < 10; s++) {
		nav_fix_t f = fix_at(300 + (s % 7) - 3, (s % 5) - 2, 0, 0);
		feed(&f);
	}
	uint32_t before = view().points, odo = view().trip.odo_m;
	for (int32_t s = 10; s < 600; s++) {
		nav_fix_t f = fix_at(300 + (s % 7) - 3, (s % 5) - 2, 0, 0);
		feed(&f);
	}
	v = view();
	CHECK(v.points == before && v.trip.odo_m == odo && !v.moving);
	CHECK(v.trip.stopped_s >= 598);
	// No fix for over a minute: the lock is lost; once it is back, the next point starts a new segment
	quiet(61);
	CHECK(!view().fix && !view().gps_lock);
	nav_fix_t f = fix_at(400, 0, 4, 90);
	feed(&f);
	CHECK(view().points == before && !view().gps_lock);
	lock_at(400, 0);
	memset(k, 0, sizeof *k);
	(void)navigate_track_each(1u, keep_pt, k);
	CHECK(k->n == 1 && k->pts[0].seg_start);
	// A restart finds the same track
	uint32_t total = view().points;
	CHECK(restart());
	CHECK(view().points == total && points() == total);
	// Clear: nothing shown, and a restart doesn't bring it back; the next point is the new track's first
	navigate_track_clear();
	navigate_poll(now);
	CHECK(view().points == 0 && points() == 0);
	CHECK(!navigate_track_oldest(&first));
	navigate_flush(now);
	CHECK(restart());
	CHECK(view().points == 0 && points() == 0);
	for (int32_t s = 0; s < 60; s++) {
		f = fix_at(500 + s, 0, 4, 90);
		feed(&f);
	}
	CHECK(view().points >= 3 && points() == view().points);
	CHECK(navigate_track_oldest(&first) && first.seg_start);
	// The ring comes round: 3000 points through 4 sectors; the newest stay, in order, the count stays honest
	navigate_track_clear();
	navigate_poll(now);
	for (int32_t s = 0; s < 3000; s++) {
		f = fix_at(1000 + s * 20, 0, 72, 90);	// 20 m a second
		now += 1000u;
		navigate_fix(&f, now);
	}
	v = view();
	CHECK(v.points > v.capacity && v.points <= v.capacity + 255u);	// the full sectors and the one filling
	CHECK(points() == v.points);
	memset(k, 0, sizeof *k);
	(void)navigate_track_each(1024u, keep_pt, k);
	bool ordered = true;
	for (uint32_t i = 1; i < k->n; i++) {
		nav_offset_dm(k->pts[i].lat, k->pts[i].lon, k->pts[i - 1].lat, k->pts[i - 1].lon, &e, &n);
		ordered = ordered && e > 0;	// each newer one further east
	}
	CHECK(ordered);
	CHECK(navigate_track_oldest(&first) && first.lon == k->pts[k->n - 1].lon);
	CHECK(restart() && view().points == v.points);
	CHECK(sim_flash_violations() == 0);
	free(k);
}

typedef struct {
	uint16_t numbers[600];
	uint16_t n;
} nums_t;

static bool keep_num(const nav_wpt_t *w, void *ctx)
{
	nums_t *k = ctx;
	if (k->n < 600)
		k->numbers[k->n++] = w->number;
	return true;
}

// Record tracks at No: a walk adds no point and writes nothing to the flash, and turning it on and off writes nothing
static void test_log_off(void)
{
	fresh();
	navigate_set_log(false);
	uint32_t units = sim_flash_units();
	for (int32_t s = 0; s < 300; s++) {
		nav_fix_t f = fix_at(s, 0, 4, 90);
		feed(&f);
	}
	navigate_set_log(true);
	navigate_set_log(false);
	now += 5000u;
	navigate_poll(now);
	CHECK(view().points == 0 && !view().log_on && sim_flash_units() == units);
}

// The track log waits for a GPS lock it trusts (navigate.c LOCK_*): 10 s of good fixes running (3D, 5 satellites or
// more, HDOP 2.5 or less), or a minute of 3D fixes whatever their HDOP and satellites; a 2D fix or a gap starts the wait
// again; the lock lasts until the fix goes stale, and comes back the same way
static void test_gps_lock(void)
{
	fresh();
	// Good fixes, walking: no point in the first 10 s, then the first one, a segment's start
	nav_fix_t f;
	for (int32_t s = 0; s < 10; s++) {
		f = fix_at(s * 20, 0, 72, 90);
		feed(&f);
	}
	CHECK(view().fix && !view().gps_lock && view().points == 0);
	f = fix_at(200, 0, 72, 90);
	feed(&f);
	CHECK(view().gps_lock && view().points == 1);
	// Lost for 6 s (stale): the lock goes; 10 s more of good fixes bring it back
	quiet(6);
	CHECK(!view().gps_lock);
	for (int32_t s = 0; s < 10; s++) {
		f = fix_at(400 + s * 20, 0, 72, 90);
		feed(&f);
	}
	CHECK(!view().gps_lock && view().points == 1);
	f = fix_at(600, 0, 72, 90);
	feed(&f);
	CHECK(view().gps_lock && view().points == 2);
	// Under bush (HDOP 4.0, or 4 satellites): a minute of 3D fixes, then it records
	for (int k = 0; k < 2; k++) {
		fresh();
		for (int32_t s = 0; s < 60; s++) {
			f = fix_at(s * 20, 0, 72, 90);
			if (k == 0)
				f.hdop10 = 40;
			else
				f.sats = 4;
			feed(&f);
		}
		CHECK(!view().gps_lock && view().points == 0);
		f = fix_at(1200, 0, 72, 90);
		f.hdop10 = k == 0 ? 40 : f.hdop10;
		f.sats = k == 1 ? 4 : f.sats;
		feed(&f);
		CHECK(view().gps_lock && view().points == 1);
	}
	// A 2D fix in the minute starts it again: a minute from the fix after it
	fresh();
	for (int32_t s = 0; s <= 90; s++) {
		f = fix_at(s * 20, 0, 72, 90);
		f.hdop10 = 40;
		f.mode = s == 30 ? 2 : 3;
		feed(&f);
	}
	CHECK(!view().gps_lock && view().points == 0);
	f = fix_at(1820, 0, 72, 90);
	f.hdop10 = 40;
	feed(&f);
	CHECK(view().gps_lock && view().points == 1);
	// A receiver that gives no quality: 10 s of fixes
	fresh();
	for (int32_t s = 0; s <= 10; s++) {
		f = fix_at(s * 20, 0, 72, 90);
		f.hdop10 = 0;
		f.sats = 0;
		f.mode = 0;
		feed(&f);
	}
	CHECK(view().gps_lock && view().points == 1);
}

static void test_waypoints(void)
{
	fresh();
	CHECK(navigate_mark(NULL) == 0 && view().last_error == NAV_ERR_NO_FIX);
	nav_fix_t f = fix_at(0, 0, 0, 0);
	feed(&f);
	CHECK(navigate_mark(NULL) == 1);
	CHECK(navigate_mark(NULL) == 0 && view().last_error == NAV_ERR_BUSY);	// one at a time: the poll writes it
	navigate_poll(now);
	nav_view_t v = view();
	CHECK(v.wpt_count == 1 && v.marked == 1);
	nav_wpt_t w;
	CHECK(navigate_wpt_find(1, &w) && strcmp(w.name, "001") == 0 && w.lat == f.lat && w.alt_m == 20);
	CHECK(navigate_wpt_at(w.slot, &w) && w.number == 1);
	f = fix_at(100, 0, 0, 0);
	feed(&f);
	CHECK(navigate_mark("HUT") == 2);
	navigate_poll(now);
	CHECK(navigate_mark(NULL) == 3);
	navigate_poll(now);
	CHECK(view().wpt_count == 3 && navigate_wpt_find(2, &w) && strcmp(w.name, "HUT") == 0);
	// Go to, rename it there, delete it: the target follows
	CHECK(navigate_goto_wpt(2));
	v = view();
	CHECK(v.target.kind == NAV_TARGET_WPT && v.target.number == 2 && strcmp(v.target.name, "HUT") == 0);
	CHECK(navigate_wpt_rename(2, "Hut East"));
	navigate_poll(now);
	CHECK(navigate_wpt_find(2, &w) && strcmp(w.name, "Hut East") == 0 && view().wpt_count == 3);
	CHECK(strcmp(view().target.name, "Hut East") == 0);
	CHECK(navigate_wpt_delete(2));
	navigate_poll(now);
	v = view();
	CHECK(v.wpt_count == 2 && !navigate_wpt_find(2, &w) && v.target.kind == NAV_TARGET_NONE);
	CHECK(!navigate_goto_wpt(2) && view().last_error == NAV_ERR_NOT_FOUND);
	// The target and the settings survive a restart; the track log, off before it, is on after it
	CHECK(navigate_goto_wpt(3));
	navigate_set_zoom(7);
	navigate_set_log(false);
	navigate_poll(now);
	now += 3000u;
	navigate_poll(now);	// saved SAVE_SOON_MS after the change
	CHECK(navigate_init(now));
	v = view();
	CHECK(v.target.kind == NAV_TARGET_WPT && v.target.number == 3 && v.zoom == 7 && v.log_on && v.wpt_count == 2);
	// Up to the limit: 500, then Full; delete 100 and mark 100 more, which needs the deleted slots back (compaction
	// through the journal)
	feed(&f);
	while (view().wpt_count < NAV_WPT_MAX) {
		CHECK(navigate_mark(NULL) != 0);
		navigate_poll(now);
	}
	CHECK(navigate_mark(NULL) == 0 && view().last_error == NAV_ERR_FULL);
	nums_t *k = calloc(1, sizeof *k);
	CHECK(navigate_wpt_each(keep_num, k) == NAV_WPT_MAX && k->n == NAV_WPT_MAX);
	for (int i = 0; i < 100; i++) {
		CHECK(navigate_wpt_delete(k->numbers[i * 3]));
		navigate_poll(now);
	}
	CHECK(view().wpt_count == NAV_WPT_MAX - 100);
	uint32_t errors = view().error_serial;
	for (int i = 0; i < 100; i++) {
		CHECK(navigate_mark(NULL) != 0);
		navigate_poll(now);
	}
	CHECK(view().wpt_count == NAV_WPT_MAX && view().error_serial == errors);
	memset(k, 0, sizeof *k);
	CHECK(navigate_wpt_each(keep_num, k) == NAV_WPT_MAX);
	bool unique = true;
	for (int i = 0; i < k->n; i++)
		for (int j = i + 1; j < k->n; j++)
			unique = unique && k->numbers[i] != k->numbers[j];
	CHECK(unique);
	CHECK(restart() && view().wpt_count == NAV_WPT_MAX);
	CHECK(sim_flash_violations() == 0);
	free(k);
}

// A cut at every unit of a waypoint write and a track sector opening: after the power comes back, the store is as it
// was or as it would be, never broken
static void test_cuts(void)
{
	for (uint32_t cut = 1; cut < 80; cut++) {
		fresh();
		nav_fix_t f = fix_at(0, 0, 0, 0);
		feed(&f);
		CHECK(navigate_mark(NULL) == 1);
		navigate_poll(now);
		CHECK(navigate_mark(NULL) == 2);
		sim_flash_cut_after(cut);
		navigate_poll(now);
		sim_flash_power_on();
		CHECK(storage_init());
		CHECK(restart());
		uint16_t n = view().wpt_count;
		nav_wpt_t w;
		CHECK((n == 1 || n == 2) && navigate_wpt_find(1, &w) && strcmp(w.name, "001") == 0);
		// and the store carries on
		feed(&f);
		uint16_t m = navigate_mark(NULL);
		navigate_poll(now);
		CHECK(m != 0 && view().wpt_count == n + 1u && navigate_wpt_find(m, &w));
	}
	// The track: a cut while the ring opens its next sector
	for (uint32_t cut = 1; cut < 40; cut += 3) {
		fresh();
		for (int32_t s = 0; s < 300; s++) {	// fills the first sector (255 points at 20 m)
			nav_fix_t f = fix_at(s * 20, 0, 72, 90);
			now += 1000u;
			navigate_fix(&f, now);
		}
		uint32_t before = view().points;
		sim_flash_cut_after(cut);
		for (int32_t s = 300; s < 320; s++) {
			nav_fix_t f = fix_at(s * 20, 0, 72, 90);
			now += 1000u;
			navigate_fix(&f, now);
		}
		sim_flash_power_on();
		CHECK(storage_init());
		CHECK(restart());
		// a point torn by the cut takes its slot but doesn't read: the count may be one over
		uint32_t after = view().points, readable = points();
		CHECK(after + 255u >= before && after <= before + 20u);
		if (!(readable == after || readable + 1u == after))
			printf("cut %u: count %u, readable %u\n", cut, after, readable);
		CHECK(readable == after || readable + 1u == after);
		lock_at(9000, 0);
		CHECK(view().points == after + 1u);
	}
}

// Mark a waypoint at a place (east, north meters from the origin), written at once; its number
static uint16_t wpt_at(int32_t e, int32_t n, const char *name)
{
	int32_t lat, lon;
	nav_move(LAT0, LON0, e * 10, n * 10, &lat, &lon);
	uint16_t number = navigate_mark_at(lat, lon, name);
	navigate_poll(now);
	return number;
}

static uint16_t course_of(const char *name, const uint16_t *pts, uint8_t count, uint16_t number)
{
	nav_course_t c;
	memset(&c, 0, sizeof c);
	c.number = number;
	snprintf(c.name, sizeof c.name, "%s", name);
	c.count = count;
	memcpy(c.points, pts, count * sizeof pts[0]);
	uint16_t got = navigate_course_save(&c);
	navigate_poll(now);
	return got;
}

static bool count_route(int32_t lat, int32_t lon, int16_t alt, void *ctx)
{
	(void)lat;
	(void)lon;
	(void)alt;
	(*(int *)ctx)++;
	return true;
}

static bool count_course(const nav_course_brief_t *c, void *ctx)
{
	(void)c;
	(*(int *)ctx)++;
	return true;
}

static void test_courses(void)
{
	fresh();
	uint16_t a = wpt_at(0, 0, "CAR"), b = wpt_at(500, 0, "BRIDGE"), c = wpt_at(1000, 300, "HUT");
	CHECK(a != 0 && b != 0 && c != 0 && view().wpt_count == 3);
	uint16_t pts[3] = { a, b, c };
	uint16_t n1 = course_of("TO HUT", pts, 3, 0);
	CHECK(n1 == 1 && view().course_count == 1);
	nav_course_t got;
	CHECK(navigate_course_find(n1, &got) && got.count == 3 && got.points[2] == c && strcmp(got.name, "TO HUT") == 0);
	CHECK(navigate_course_at(got.slot, &got) && got.number == n1);
	// An edit keeps the number; the old record goes
	uint16_t two[2] = { a, c };
	CHECK(course_of("SHORT", two, 2, n1) == n1);
	CHECK(view().course_count == 1 && navigate_course_find(n1, &got) && got.count == 2 && strcmp(got.name, "SHORT") == 0);
	int n = 0;
	CHECK(navigate_course_each(count_course, &n) == 1 && n == 1);
	// Edits wear through the 64 slots: compaction through the journal keeps them coming
	for (int i = 0; i < 150; i++) {
		CHECK(course_of("SHORT", two, 2, n1) == n1);
	}
	CHECK(view().course_count == 1 && view().error_serial == 0);
	// Up to NAV_COURSE_MAX, then full; a delete makes room and its number comes back
	for (int i = 1; i < NAV_COURSE_MAX; i++)
		CHECK(course_of("C", pts, 3, 0) != 0);
	CHECK(view().course_count == NAV_COURSE_MAX);
	CHECK(course_of("ONE MORE", pts, 3, 0) == 0 && view().last_error == NAV_ERR_COURSES_FULL);
	CHECK(navigate_course_delete(5));
	navigate_poll(now);
	CHECK(view().course_count == NAV_COURSE_MAX - 1 && !navigate_course_find(5, &got));
	CHECK(course_of("AGAIN", pts, 3, 0) == 5);
	// A restart finds them all
	CHECK(restart() && view().course_count == NAV_COURSE_MAX);
	CHECK(navigate_course_find(n1, &got) && strcmp(got.name, "SHORT") == 0);
	nav_course_brief_t br;
	CHECK(navigate_course_brief_at(got.slot, &br) && br.number == n1 && br.count == 2 && strcmp(br.name, "SHORT") == 0);
	// A waypoint deleted leaves every course; the next new one, which gets its number, joins none
	CHECK(navigate_wpt_delete(c));
	navigate_poll(now);
	CHECK(navigate_course_find(n1, &got) && got.count == 1 && got.points[0] == a);
	CHECK(navigate_course_find(2, &got) && got.count == 2 && got.points[0] == a && got.points[1] == b);
	CHECK(restart());	// (the lowest free number is worked out again: c's)
	CHECK(wpt_at(70, 70, "NEW") == c);
	CHECK(navigate_course_find(2, &got) && got.count == 2 && view().course_count == NAV_COURSE_MAX);
	CHECK(sim_flash_violations() == 0);
	// A cut while a course is written leaves the old one or the new one, and the store carries on
	for (uint32_t cut = 1; cut < 24; cut++) {
		fresh();
		uint16_t p1 = wpt_at(0, 0, "P"), p2 = wpt_at(100, 0, "Q");
		uint16_t two2[2] = { p1, p2 };
		uint16_t num = course_of("OLD", two2, 2, 0);
		nav_course_t cc;
		memset(&cc, 0, sizeof cc);
		cc.number = num;
		snprintf(cc.name, sizeof cc.name, "NEW");
		cc.count = 1;
		cc.points[0] = p2;
		CHECK(navigate_course_save(&cc) == num);
		sim_flash_cut_after(cut);
		navigate_poll(now);
		sim_flash_power_on();
		CHECK(storage_init());
		CHECK(restart());
		CHECK(navigate_course_find(num, &got) &&
		      ((strcmp(got.name, "OLD") == 0 && got.count == 2) || (strcmp(got.name, "NEW") == 0 && got.count == 1)));
		CHECK(course_of("MORE", two2, 2, 0) != 0 && view().course_count >= 2);
	}
}

static void walk_to(int32_t e0, int32_t n0, int32_t e1, int32_t n1, int32_t step)
{
	int32_t steps = (abs(e1 - e0) > abs(n1 - n0) ? abs(e1 - e0) : abs(n1 - n0)) / step;
	for (int32_t i = 0; i <= steps; i++) {
		nav_fix_t f = fix_at(e0 + (e1 - e0) * i / (steps ? steps : 1), n0 + (n1 - n0) * i / (steps ? steps : 1), 4, 90);
		feed(&f);
	}
}

static void test_follow(void)
{
	fresh();
	uint16_t a = wpt_at(200, 0, "A"), b = wpt_at(600, 0, "B"), c = wpt_at(1000, 400, "C");
	uint16_t pts[3] = { a, b, c };
	uint16_t course = course_of("ABC", pts, 3, 0);
	nav_fix_t f = fix_at(0, 0, 0, 0);
	feed(&f);
	CHECK(navigate_goto_course(course, false));
	navigate_poll(now);
	nav_view_t v = view();
	CHECK(v.target.kind == NAV_TARGET_COURSE && v.target.leg == 0 && v.target.legs == 3 && strcmp(v.target.name, "A") == 0);
	CHECK(strcmp(v.target.course, "ABC") == 0 && !v.target.done);
	// the way after A: A-B 400 m, B-C 566 m
	CHECK(v.target.rest_m >= 960 && v.target.rest_m <= 970);
	int route = 0;
	CHECK(navigate_route_each(count_route, &route) == 3 && route == 3);
	// Walk to A: the next point is B
	walk_to(0, 0, 200, 0, 5);
	v = view();
	CHECK(v.target.leg == 1 && strcmp(v.target.name, "B") == 0 && v.target.rest_m >= 560 && v.target.rest_m <= 570);
	// Pass B 80 m off to the north, already nearer C than B is: on to C
	walk_to(200, 0, 600, 80, 5);
	walk_to(600, 80, 680, 120, 5);
	v = view();
	CHECK(v.target.leg == 2 && strcmp(v.target.name, "C") == 0 && v.target.rest_m == 0);
	walk_to(680, 120, 1000, 400, 5);
	v = view();
	CHECK(v.target.done && v.target.kind == NAV_TARGET_COURSE);
	(void)route;
	// Reverse: from C
	CHECK(navigate_goto_course(course, true));
	navigate_poll(now);
	v = view();
	CHECK(v.target.reverse && v.target.leg == 0 && strcmp(v.target.name, "C") == 0 && !v.target.done);
	// A restart keeps the course and its point; a deleted waypoint drops out of it
	walk_to(1000, 400, 1000, 400, 5);	// at C: on to B
	CHECK(strcmp(view().target.name, "B") == 0);
	now += 3000u;
	navigate_poll(now);
	CHECK(restart());
	navigate_poll(now);
	v = view();
	CHECK(v.target.kind == NAV_TARGET_COURSE && v.target.leg == 1 && strcmp(v.target.name, "B") == 0 && v.target.reverse);
	CHECK(navigate_wpt_delete(b));
	navigate_poll(now);
	navigate_poll(now);
	v = view();
	CHECK(v.target.kind == NAV_TARGET_COURSE && v.target.legs == 2 && v.target.leg == 1 && strcmp(v.target.name, "A") == 0);
	// Deleting the course stops it
	CHECK(navigate_course_delete(course));
	navigate_poll(now);
	CHECK(view().target.kind == NAV_TARGET_NONE);
}

static void test_tracback(void)
{
	fresh();
	// 1 km east, then a bend 300 m north
	walk_to(0, 0, 1000, 0, 2);
	walk_to(1000, 0, 1000, 300, 2);
	uint32_t pts = view().points;
	CHECK(pts >= 75);
	CHECK(navigate_tracback());
	navigate_poll(now);
	nav_view_t v = view();
	CHECK(v.target.kind == NAV_TARGET_TRACBACK && !v.target.done);
	// the first point back is 60 m or more away, along the northward leg
	int32_t e, n;
	nav_fix_t here = fix_at(1000, 300, 0, 0);
	CHECK(nav_distance_m(here.lat, here.lon, v.target.lat, v.target.lon) >= 60);
	nav_offset_dm(LAT0, LON0, v.target.lat, v.target.lon, &e, &n);
	CHECK(abs(e - 10000) < 100 && n < 2500 && n > 2000);
	// the way back measured, a pass at a time: about 1.3 km less the first step
	for (int i = 0; i < 4 && view().target.rest_m == UINT32_MAX; i++)
		navigate_poll(now);
	v = view();
	CHECK(v.target.rest_m >= 1150 && v.target.rest_m <= 1250);
	// Walk back along it: each point reached gives the next, and the start ends it
	walk_to(1000, 300, 1000, 0, 2);
	v = view();
	nav_offset_dm(LAT0, LON0, v.target.lat, v.target.lon, &e, &n);
	// the corner reached: the point gone to is on the east leg, 60 m or more from the last one, and the way on is
	// about its distance from the start
	CHECK(e < 9800 && e > 8500 && abs(n) < 100 && !v.target.done);
	CHECK(abs((int32_t)v.target.rest_m - e / 10) < 30);
	walk_to(1000, 0, 0, 0, 2);
	CHECK(view().target.done);
	// No fix, no TracBack
	quiet(10);
	CHECK(!navigate_tracback() && view().last_error == NAV_ERR_NO_FIX);
}

static void test_climb_and_settings(void)
{
	fresh();
	// up 100 m over 200 fixes, with 3 m of wander; then down 60 m
	for (int i = 0; i <= 200; i++) {
		nav_fix_t f = fix_at(i, 0, 3, 90);
		f.alt_m = (int16_t)(100 + i / 2 + ((i % 3) - 1) * 3);
		feed(&f);
	}
	nav_view_t v = view();
	CHECK(v.trip.ascent_m >= 80 && v.trip.ascent_m <= 105 && v.trip.descent_m <= 10);
	for (int i = 0; i <= 120; i++) {
		nav_fix_t f = fix_at(200 + i, 0, 3, 90);
		f.alt_m = (int16_t)(200 - i / 2);
		feed(&f);
	}
	v = view();
	CHECK(v.trip.descent_m >= 45 && v.trip.descent_m <= 65);
	// standing with ±4 m of wander adds nothing
	uint32_t up = view().trip.ascent_m, down = view().trip.descent_m;
	for (int i = 0; i < 300; i++) {
		nav_fix_t f = fix_at(320, 0, 0, 0);
		f.alt_m = (int16_t)(140 + ((i * 7) % 9) - 4);
		feed(&f);
	}
	CHECK(view().trip.ascent_m - up <= 10 && view().trip.descent_m - down <= 10);
	// Settings and the zoom survive a restart; so do ascent and descent
	nav_settings_t set = { true, 23, 52, true, 40, 7, true, true, 7, true, true, true };
	navigate_set_settings(&set);
	navigate_set_zoom(NAV_ZOOM_AUTO);
	navigate_poll(now);
	now += 3000u;
	navigate_poll(now);
	uint32_t asc = view().trip.ascent_m;
	CHECK(restart());
	v = view();
	CHECK(v.set.magnetic && v.set.variation == 23 && v.set.utc_q == 52 && v.set.track_up && v.zoom == NAV_ZOOM_AUTO);
	CHECK(v.set.log_m == 40 && v.set.pan == 7);
	CHECK(v.set.aprs && v.set.aprs_simplex && v.set.aprs_range == 7 && v.set.aprs_old);
	CHECK(v.set.topo_hidden && v.set.names_hidden);
	CHECK(v.trip.ascent_m == asc);
	// An APRS range the settings don't have is the default (10 km)
	set.aprs_range = 0;
	navigate_set_settings(&set);
	CHECK(view().set.aprs_range == NAV_APRS_RANGE_DEFAULT && NAV_APRS_RANGE_DEFAULT * NAV_APRS_RANGE_STEP_M == 10000u);
	set.aprs_range = NAV_APRS_RANGE_MAX + 1u;
	navigate_set_settings(&set);
	CHECK(view().set.aprs_range == NAV_APRS_RANGE_DEFAULT);
	// A panning speed the map doesn't have is the default
	set.pan = 11;
	navigate_set_settings(&set);
	CHECK(view().set.pan == NAV_PAN_DEFAULT);
	set.pan = 0;
	navigate_set_settings(&set);
	CHECK(view().set.pan == NAV_PAN_DEFAULT);
	navigate_trip_reset();
	navigate_poll(now);
	CHECK(view().trip.ascent_m == 0 && view().trip.descent_m == 0);
	// A mark at a point needs no fix
	quiet(10);
	CHECK(wpt_at(50, 50, "THERE") != 0 && view().wpt_count == 1);
}

// The sunrise equation in double, as a reference for the integer one
static int sun_ref(double when, double lat, double lon, double *rise, double *set)
{
	const double rad = M_PI / 180.0;
	double t = when / 86400.0 - 0.5, n = floor(t + lon / 360.0 + 0.5), noon = n - lon / 360.0;
	double m = fmod(357.5291 + 0.98560028 * noon, 360.0);
	double c = 1.9148 * sin(m * rad) + 0.02 * sin(2 * m * rad) + 0.0003 * sin(3 * m * rad);
	double l = fmod(m + c + 180.0 + 102.9372, 360.0);
	double transit = noon + 0.0053 * sin(m * rad) - 0.0069 * sin(2 * l * rad);
	double sd = sin(l * rad) * sin(23.4397 * rad), cd = cos(asin(sd));
	double cw = (sin(-0.833 * rad) - sin(lat * rad) * sd) / (cos(lat * rad) * cd);
	if (cw <= -1.0)
		return NAV_SUN_UP;
	if (cw >= 1.0)
		return NAV_SUN_DOWN;
	double w = acos(cw) / rad;
	*rise = (transit - w / 360.0 + 0.5) * 86400.0;
	*set = (transit + w / 360.0 + 0.5) * 86400.0;
	return NAV_SUN_OK;
}

// Seconds since 2000-01-01 00:00 UTC
static uint32_t utc(int y, int mo, int d, int h, int mi)
{
	static const int before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
	uint32_t days = 0;
	for (int i = 2000; i < y; i++)
		days += (i % 4 == 0 && (i % 100 != 0 || i % 400 == 0)) ? 366u : 365u;
	days += (uint32_t)before[mo - 1] + (uint32_t)d - 1u;
	if (mo > 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))
		days++;
	return days * 86400u + (uint32_t)h * 3600u + (uint32_t)mi * 60u;
}

// The track log's spacing: a point every 15 m by default, every 5 to 50 m in steps of 5 when set; a spacing the
// settings don't offer is the default
static void test_spacing(void)
{
	fresh();
	CHECK(view().set.log_m == NAV_LOG_M_DEFAULT && NAV_LOG_M_DEFAULT == 15u && view().set.pan == NAV_PAN_DEFAULT);
	nav_settings_t set = view().set;
	set.log_m = 30;
	navigate_set_settings(&set);
	CHECK(view().set.log_m == 30);
	// 1 m/s east for 300 s: the first point, then one every 30 m
	for (int32_t s2 = 0; s2 < 300; s2++) {
		nav_fix_t f = fix_at(s2, 0, 4, 90);
		feed(&f);
	}
	uint32_t at30 = view().points;
	CHECK(at30 >= 9 && at30 <= 11);
	set.log_m = 50;
	navigate_set_settings(&set);
	for (int32_t s2 = 300; s2 < 600; s2++) {
		nav_fix_t f = fix_at(s2, 0, 4, 90);
		feed(&f);
	}
	uint32_t at50 = view().points - at30;
	CHECK(at50 >= 5 && at50 <= 7);
	// 5 m: a point every 5 s at 1 m/s
	set.log_m = 5;
	navigate_set_settings(&set);
	CHECK(view().set.log_m == 5);
	for (int32_t s2 = 600; s2 < 700; s2++) {
		nav_fix_t f = fix_at(s2, 0, 4, 90);
		feed(&f);
	}
	uint32_t at5 = view().points - at30 - at50;
	CHECK(at5 >= 19 && at5 <= 21);
	set.log_m = 10;
	navigate_set_settings(&set);
	CHECK(view().set.log_m == 10);
	// 17 m isn't a step of the setting, nor 0 or 55 m in range: each becomes 15 m
	set.log_m = 0;
	navigate_set_settings(&set);
	CHECK(view().set.log_m == NAV_LOG_M_DEFAULT);
	set.log_m = 17;
	navigate_set_settings(&set);
	CHECK(view().set.log_m == NAV_LOG_M_DEFAULT);
	set.log_m = 55;
	navigate_set_settings(&set);
	CHECK(view().set.log_m == NAV_LOG_M_DEFAULT);
}

// Memory: every course, and every waypoint with the courses, at once; the oldest waypoints (by when they were marked)
// and the oldest quarter of the track when nearly full
static void test_clear_and_trim(void)
{
	fresh();
	// 60 waypoints, each marked a second after the one before
	for (int32_t i = 0; i < 60; i++) {
		nav_fix_t f = fix_at(i * 30, 0, 4, 90);
		feed(&f);
		CHECK(wpt_at(i * 30, 10, NULL) == (uint16_t)(i + 1));
	}
	uint16_t ends[2] = { 1, 60 };
	CHECK(course_of("ENDS", ends, 2, 0) == 1 && view().wpt_count == 60 && view().course_count == 1);
	// The 50 oldest go, out of the course too
	CHECK(navigate_wpt_trim());
	navigate_poll(now);
	nav_wpt_t w;
	nav_course_t c;
	CHECK(view().wpt_count == 10);
	CHECK(!navigate_wpt_find(1, &w) && !navigate_wpt_find(50, &w) && navigate_wpt_find(51, &w) && navigate_wpt_find(60, &w));
	CHECK(navigate_course_find(1, &c) && c.count == 1 && c.points[0] == 60);
	// Every course; the waypoints stay
	CHECK(navigate_course_clear());
	navigate_poll(now);
	CHECK(view().course_count == 0 && view().wpt_count == 10 && !navigate_course_find(1, &c));
	CHECK(course_of("AGAIN", &ends[1], 1, 0) == 1);
	// Every waypoint and course; the numbers start again at 1, and a restart finds the same
	CHECK(navigate_goto_wpt(60));
	navigate_poll(now);
	CHECK(navigate_wpt_clear());
	navigate_poll(now);
	CHECK(view().wpt_count == 0 && view().course_count == 0 && view().target.kind == NAV_TARGET_NONE);
	CHECK(wpt_at(0, 0, NULL) == 1);
	CHECK(restart() && view().wpt_count == 1 && view().course_count == 0);
	// The track round the ring: 3 full sectors and the one filling, so a quarter is one sector, the oldest
	for (int32_t s2 = 0; s2 < 1000; s2++) {
		nav_fix_t f = fix_at(5000 + s2 * 20, 0, 72, 90);
		now += 1000u;
		navigate_fix(&f, now);
	}
	nav_point_t oldest, after;
	uint32_t before = view().points;
	CHECK(navigate_track_oldest(&oldest));
	CHECK(navigate_track_trim());
	navigate_poll(now);
	CHECK(view().points == before - 255u && points() == view().points);
	CHECK(navigate_track_oldest(&after) && after.lon > oldest.lon);	// further east: newer
	navigate_flush(now);
	CHECK(restart() && view().points == before - 255u);
	// Nothing to trim on an empty track
	navigate_track_clear();
	navigate_poll(now);
	CHECK(navigate_track_trim());
	navigate_poll(now);
	CHECK(view().points == 0);
	CHECK(sim_flash_violations() == 0);
}

// The track as a copy reads it (navigate_track_after), oldest first, with each point's place and where the read ended
#define TRAIL_MAX	4096u
typedef struct {
	nav_point_t p[TRAIL_MAX];
	nav_track_at_t at[TRAIL_MAX], end;
	uint32_t n;
	bool from_oldest;
} trail_t;

static bool trail_pt(const nav_point_t *p, const nav_track_at_t *at, void *ctx)
{
	trail_t *t = ctx;
	if (t->n < TRAIL_MAX) {
		t->p[t->n] = *p;
		t->at[t->n++] = *at;
	}
	return true;
}

static void trail_read(trail_t *t, const nav_track_at_t *after)
{
	t->n = 0;
	t->end.seq = 0xFFFFFFFFu;
	t->end.idx = 0xFFFFu;
	(void)navigate_track_after(after, TRAIL_MAX, &t->from_oldest, &t->end, trail_pt, t);
}

static bool same_pt(const nav_point_t *a, const nav_point_t *b)
{
	return a->lat == b->lat && a->lon == b->lon && a->time == b->time && a->alt_m == b->alt_m;
}

// The newest-first reader gives the same points as the trail, the other way round, with the same segment starts
typedef struct {
	const trail_t *t;
	uint32_t n;
	bool same;
} mirror_t;

static bool mirror_pt(const nav_point_t *p, void *ctx)
{
	mirror_t *m = ctx;
	if (m->n >= m->t->n) {
		m->same = false;
		return false;
	}
	const nav_point_t *q = &m->t->p[m->t->n - 1u - m->n];
	// (the oldest point: nothing before it for the reader to start a segment after)
	m->same = m->same && same_pt(p, q) && (p->seg_start == q->seg_start || m->n + 1u == m->t->n);
	m->n++;
	return true;
}

static bool mirrored(const trail_t *t)
{
	mirror_t m = { t, 0, true };
	(void)navigate_track_each(100000u, mirror_pt, &m);
	return m.same && m.n == t->n;
}

// Driving east at 20 m a second until n more points are logged (the newest point's place moved that often), the
// housekeeping's poll each second too
static void drive(uint32_t n, int32_t *east)
{
	while (n > 0) {
		nav_track_at_t o, a = { 0, 0 }, b = { 0, 0 };
		bool had = navigate_track_ends(&o, &a);
		nav_fix_t f = fix_at(*east, 0, 72, 90);
		*east += 20;
		feed(&f);
		if (navigate_track_ends(&o, &b) && (!had || b.seq != a.seq || b.idx != a.idx))
			n--;
	}
}

// The deletes by time, run to their end: how many are done
static uint16_t forgets_run(void)
{
	uint8_t waiting = 0;
	uint16_t done = 0;
	for (int i = 0; i < 200; i++) {
		navigate_track_forgets(&waiting, &done);
		if (waiting == 0)
			break;
		now += 100u;
		navigate_poll(now);
	}
	return done;
}

static uint8_t trk_mark(uint32_t ring)
{
	return sim_flash_data[NAV_ADDR + (8u + ring) * 4096u + 12u];
}

// A delete of points a to b (of total, logged in one go) with the power cut after so many units of flash writing,
// then a restart: every point read is one of those logged, whole, and only the span's may be missing; the same delete
// asked again finishes it, and the track goes on
static void forget_cut(uint32_t total, uint32_t a, uint32_t b, uint32_t cut, trail_t *ref, trail_t *got)
{
	sim_flash_create(NAV_ADDR + NAV_SECTORS_APRS * 4096u, &map_aprs);
	CHECK(storage_init());
	CHECK(restart());
	int32_t east = 0;
	lock_at(0, 0);
	drive(total - 1u, &east);
	navigate_flush(now);
	trail_read(ref, NULL);
	CHECK(ref->n == total);
	CHECK(navigate_track_forget(ref->p[a].time, ref->p[b].time));
	sim_flash_cut_after(cut);
	for (int i = 0; i < 40; i++) {	// 4 s: the delete, and the state's save 2 s after it
		now += 100u;
		navigate_poll(now);
	}
	bool was_cut = sim_flash_is_cut();
	sim_flash_power_on();
	CHECK(storage_init());
	CHECK(restart());
	trail_read(got, NULL);
	uint32_t r = 0;
	bool whole = true, rest = true;
	for (uint32_t i = 0; i < got->n; i++) {
		while (r < ref->n && !same_pt(&got->p[i], &ref->p[r])) {
			rest = rest && r >= a && r < b;
			r++;
		}
		whole = whole && r < ref->n;
		r++;
	}
	for (; r < ref->n; r++)
		rest = rest && r >= a && r < b;
	if (!(whole && rest && mirrored(got)))
		printf("forget_cut(%u, %u, %u) cut %u: %u read, whole %d, the rest %d\n", (unsigned)total, (unsigned)a,
		       (unsigned)b, (unsigned)cut, (unsigned)got->n, whole, rest);
	CHECK(whole && rest && mirrored(got));
	if (!was_cut)
		CHECK(got->n == total - (b - a));	// (the cut would have come after it was done)
	CHECK(navigate_track_forget(ref->p[a].time, ref->p[b].time) && forgets_run() == 1);
	trail_read(got, NULL);
	CHECK(got->n == total - (b - a) && mirrored(got) && same_pt(&got->p[a], &ref->p[b]));
	if (a != 0)
		CHECK(same_pt(&got->p[a - 1u], &ref->p[a - 1u]) && got->p[a].seg_start);
	drive(3, &east);
	CHECK(points() == total - (b - a) + 3u && sim_flash_violations() == 0);
	navigate_flush(now);
	CHECK(restart() && points() == total - (b - a) + 3u);
}

// A time span of the track deleted (navigate_track_forget, 4.1): the span's points go and no other; the point after
// them reads as a segment's first; a sector left without a point is marked and passed by unread; the oldest ones left
// so are given back; a track left without a point is cleared; a copy's place past deleted slots; four wait at most;
// the ring comes round over what was deleted; a power cut leaves each point whole or gone
static void test_forget(void)
{
	trail_t *ref = calloc(1, sizeof *ref), *got = calloc(1, sizeof *got);
	sim_flash_create(NAV_ADDR + NAV_SECTORS_APRS * 4096u, &map_aprs);
	CHECK(storage_init());
	CHECK(restart());
	CHECK(!navigate_track_forget(10, 10) && !navigate_track_forget(10, 5));	// a span of nothing
	// 1200 points in one segment: sectors 1 to 4 full (255 each), 180 in the fifth
	int32_t east = 0;
	lock_at(0, 0);
	drive(1199, &east);
	trail_read(ref, NULL);
	CHECK(ref->n == 1200 && ref->from_oldest && ref->p[0].seg_start && !ref->p[300].seg_start && !ref->p[900].seg_start);
	CHECK(ref->at[0].seq == 1 && ref->at[0].idx == 0 && ref->at[1199].seq == 5 && ref->at[1199].idx == 179);
	CHECK(ref->end.seq == 5 && ref->end.idx == 179 && mirrored(ref));
	uint32_t reads = sim_flash_reads();
	CHECK(points() == 1200);
	uint32_t whole = sim_flash_reads() - reads;
	// The middle 600 go: points 300 to 899, the third sector with them (510 to 764)
	uint8_t waiting;
	uint16_t done;
	CHECK(navigate_track_forget(ref->p[300].time, ref->p[900].time));
	navigate_track_forgets(&waiting, &done);
	CHECK(waiting == 1 && done == 0);
	CHECK(forgets_run() == 1);
	trail_read(got, NULL);
	CHECK(got->n == 600 && mirrored(got) && view().points == 1200);	// the slots stay taken
	bool same = true;
	for (uint32_t i = 0; i < 600 && i < got->n; i++) {
		const nav_point_t *q = &ref->p[i < 300 ? i : i + 600];
		same = same && same_pt(&got->p[i], q) && got->p[i].seg_start == (i == 300 ? true : q->seg_start);
	}
	CHECK(same);	// what is left, in order, and no line from point 299 to point 900
	CHECK(got->end.seq == 5 && got->end.idx == 179);
	CHECK(trk_mark(0) == 0xFF && trk_mark(1) == 0xFF && trk_mark(2) == 0x00 && trk_mark(3) == 0xFF && trk_mark(4) == 0xFF);
	reads = sim_flash_reads();
	CHECK(points() == 600);
	CHECK(sim_flash_reads() - reads + 12u < whole);	// the marked sector's slots aren't read
	nav_point_t pt;
	CHECK(navigate_track_oldest(&pt) && same_pt(&pt, &ref->p[0]));
	// A copy's place: the last point before the gap, one deleted since (in a sector with points left and in the
	// marked one), the last one deleted, the first after, the newest
	static const uint16_t from[] = { 299, 400, 600, 899 };
	for (uint32_t i = 0; i < 4; i++) {
		trail_read(got, &ref->at[from[i]]);
		CHECK(!got->from_oldest && got->n == 300 && same_pt(&got->p[0], &ref->p[900]) && got->p[0].seg_start &&
		      !got->p[1].seg_start && got->at[0].seq == ref->at[900].seq && got->at[0].idx == ref->at[900].idx);
	}
	trail_read(got, &ref->at[900]);
	CHECK(got->n == 299 && same_pt(&got->p[0], &ref->p[901]) && !got->p[0].seg_start);
	trail_read(got, &ref->at[1199]);
	CHECK(got->n == 0 && !got->from_oldest && got->end.seq == 5 && got->end.idx == 179);
	// The oldest 300 go too: the first three sectors hold no point now, and the track starts at the fourth
	CHECK(navigate_track_forget(ref->p[0].time, ref->p[300].time));
	CHECK(forgets_run() == 2);
	nav_track_at_t oldest, newest;
	CHECK(navigate_track_ends(&oldest, &newest) && oldest.seq == 4 && newest.seq == 5 && newest.idx == 179);
	CHECK(view().points == 255u + 180u && points() == 300);
	CHECK(navigate_track_oldest(&pt) && same_pt(&pt, &ref->p[900]));
	trail_read(got, &ref->at[299]);		// a place the track no longer holds: from its oldest
	CHECK(got->from_oldest && got->n == 300 && same_pt(&got->p[0], &ref->p[900]) && mirrored(got));
	navigate_flush(now);
	CHECK(restart() && view().points == 255u + 180u && points() == 300);
	// A span with no point in it: nothing is written
	uint32_t units = sim_flash_units();
	CHECK(navigate_track_forget(1, ref->p[0].time) && forgets_run() == 1);	// (the count starts again with the radio)
	CHECK(navigate_track_forget(ref->p[1199].time + 1u, 0xFFFFFFFFu) && forgets_run() == 2);
	CHECK(sim_flash_units() == units && points() == 300);
	// The newest 100 go: a copy that has them all gets nothing, and its place moves past them; one that hasn't
	// too. The next point logged reads as a segment's first: nothing joins it to point 1099
	CHECK(navigate_track_forget(ref->p[1100].time, ref->p[1199].time + 1u) && forgets_run() == 3);
	CHECK(points() == 200 && view().points == 255u + 180u);
	trail_read(got, &ref->at[1099]);
	CHECK(got->n == 0 && !got->from_oldest && got->end.seq == 5 && got->end.idx == 179);
	drive(3, &east);
	trail_read(got, &ref->at[1099]);
	CHECK(got->n == 3 && got->p[0].seg_start && !got->p[1].seg_start && !got->p[2].seg_start);
	trail_read(got, NULL);
	CHECK(got->n == 203 && mirrored(got));
	// Four wait at most, done in the order they came
	for (uint32_t i = 0; i < NAV_FORGET_MAX; i++)
		CHECK(navigate_track_forget(1u + i, 2u + i));
	CHECK(!navigate_track_forget(100, 200));
	navigate_track_forgets(&waiting, &done);
	CHECK(waiting == NAV_FORGET_MAX && done == 3);
	CHECK(forgets_run() == 3u + NAV_FORGET_MAX && points() == 203);
	// Every point: the track is cleared, and the next point starts it again
	CHECK(navigate_track_forget(1, 0xFFFFFFFFu) && forgets_run() == 4u + NAV_FORGET_MAX);
	CHECK(view().points == 0 && points() == 0 && !navigate_track_oldest(&pt) && !navigate_track_ends(&oldest, &newest));
	trail_read(got, &ref->at[1199]);
	CHECK(got->n == 0 && got->from_oldest && got->end.seq == 0xFFFFFFFFu);
	drive(5, &east);
	CHECK(view().points == 5 && points() == 5 && navigate_track_ends(&oldest, &newest) && oldest.seq == 6);
	CHECK(sim_flash_violations() == 0);

	// While the track goes on being logged: a long one (12 sectors), its middle third deleted as points come
	sim_flash_create(NAV_ADDR + NAV_SECTORS_APRS * 4096u, &map_aprs);
	CHECK(storage_init());
	CHECK(restart());
	east = 0;
	lock_at(0, 0);
	drive(2999, &east);
	trail_read(ref, NULL);
	CHECK(ref->n == 3000);
	CHECK(navigate_track_forget(ref->p[1000].time, ref->p[2000].time));
	drive(40, &east);
	navigate_track_forgets(&waiting, &done);
	CHECK(waiting == 0 && done == 1);
	trail_read(got, NULL);
	CHECK(got->n == 2040 && mirrored(got) && same_pt(&got->p[999], &ref->p[999]) &&
	      same_pt(&got->p[1000], &ref->p[2000]) && got->p[1000].seg_start && same_pt(&got->p[1999], &ref->p[2999]));
	CHECK(sim_flash_violations() == 0);

	// The ring comes round over deleted points (4 sectors): a whole sector of them (marked) and part of the next
	fresh();
	east = 0;
	lock_at(0, 0);
	drive(899, &east);	// sectors 1 to 3 full, 135 in the fourth
	trail_read(ref, NULL);
	CHECK(ref->n == 900);
	CHECK(navigate_track_forget(ref->p[255].time, ref->p[600].time) && forgets_run() == 1);
	CHECK(trk_mark(1) == 0x00 && points() == 900 - 345);
	drive(300, &east);	// into the fifth sector: the first is written over
	trail_read(got, NULL);
	CHECK(got->n == 1200 - 255 - 345 && mirrored(got) && same_pt(&got->p[0], &ref->p[600]));
	drive(600, &east);	// and over the marked one and the one after
	trail_read(got, NULL);
	CHECK(mirrored(got) && got->n == points() && got->n >= 3u * 255u && got->n == view().points);
	bool ordered = true;
	for (uint32_t i = 1; i < got->n; i++)
		ordered = ordered && got->p[i].time > got->p[i - 1].time;
	CHECK(ordered && trk_mark(0) == 0xFF && trk_mark(1) == 0xFF && trk_mark(2) == 0xFF && trk_mark(3) == 0xFF);
	CHECK(sim_flash_violations() == 0);

	// A power cut in the middle: each point of the span is whole or gone, the rest untouched, and the same delete
	// asked again finishes it. Every cut there can be in a short track (12 of 30 points, across the chunks they are
	// read in); a sample of them in 300 of 700 points over two sectors; and where the first sector goes whole: its
	// last points, its header's mark, the state saved with the track's new start
	for (uint32_t cut = 1; cut <= 12u * 17u + 2u; cut++)
		forget_cut(30, 9, 21, cut, ref, got);
	static const uint32_t cuts[] = { 1, 2, 7, 8, 9, 15, 16, 17, 23, 24, 100, 135, 136, 137, 720, 721, 1500, 2399, 2400,
					 2401, 3000, 4795, 4800, 4801, 5099, 5100, 5101 };
	for (uint32_t c = 0; c < sizeof cuts / sizeof cuts[0]; c++)
		forget_cut(700, 200, 500, cuts[c], ref, got);
	static const uint32_t ends[] = { 4216, 4217, 4334, 4335, 4336, 4337, 4338, 4400, 4464, 4465, 4466, 4600 };
	for (uint32_t c = 0; c < sizeof ends / sizeof ends[0]; c++)
		forget_cut(300, 0, 255, ends[c], ref, got);
	for (uint32_t cut = 3; cut < 4700u; cut += 13u)	// and all along it
		forget_cut(300, 0, 255, cut, ref, got);
	free(ref);
	free(got);
}

typedef struct {
	uint32_t n, direct;
	int32_t first_lat;
	uint16_t first_course;
	bool first_direct;
	char first_call[NAV_APRS_CALL_LEN + 1];
} aprs_seen_t;

static bool see_aprs(const nav_aprs_pt_t *p, void *ctx)
{
	aprs_seen_t *a = ctx;
	if (a->n++ == 0) {
		a->first_lat = p->lat;
		a->first_course = p->course;
		a->first_direct = p->direct;
		snprintf(a->first_call, sizeof a->first_call, "%s", p->call);
	}
	a->direct += p->direct ? 1u : 0u;
	return true;
}

static aprs_seen_t aprs_seen(void)
{
	aprs_seen_t a;
	memset(&a, 0, sizeof a);
	(void)navigate_aprs_each(now, NAV_APRS_SHOW_S, see_aprs, &a);
	return a;
}

// Other stations heard direct on APRS: logged apart from the track with the setting on and a clock, read back newest
// first for a day (or all), round their own ring, their oldest quarter trimmed, cleared on their own
static void test_aprs_log(void)
{
	sim_flash_create(NAV_ADDR + NAV_SECTORS_APRS * 4096u, &map_aprs);
	CHECK(storage_init());
	CHECK(restart());
	nav_view_t v = view();
	CHECK(v.aprs_capacity == 3u * 170u && v.aprs_points == 0 && v.capacity == 27u * 255u && !v.set.aprs);
	// Off by default; on, nothing without a clock (no fix since start-up)
	navigate_aprs_heard("ZL1ABC-7", LAT0, LON0, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	CHECK(view().aprs_points == 0);
	nav_settings_t set = view().set;
	set.aprs = true;
	navigate_set_settings(&set);
	navigate_aprs_heard("ZL1ABC-7", LAT0, LON0, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	CHECK(view().aprs_points == 0);
	// A fix, then 600 positions a minute apart from three stations: every sector, newest first
	lock_at(0, 0);
	for (int32_t i = 0; i < 600; i++) {
		char call[12];
		snprintf(call, sizeof call, "ZL%dXYZ-%d", (int)(i % 3), 1 + (int)(i % 3));
		now += 60000u;
		navigate_aprs_heard(call, LAT0 + i * 100, LON0, NAV_COURSE_NONE, true, now);
		navigate_poll(now);
	}
	aprs_seen_t a = aprs_seen();
	CHECK(view().aprs_points == 600 && a.n == 600 && a.first_lat == LAT0 + 599 * 100 &&
	      strcmp(a.first_call, "ZL2XYZ-3") == 0);
	CHECK(view().points == 1);	// the track kept its own
	// Round the ring: the oldest sector goes, every one but the newest is kept full
	for (int32_t i = 600; i < 700; i++) {
		now += 60000u;
		navigate_aprs_heard("ZL1ABC", LAT0 + i * 100, LON0, NAV_COURSE_NONE, true, now);
		navigate_poll(now);
	}
	a = aprs_seen();
	CHECK(view().aprs_points == 530 && a.n == 530 && a.first_lat == LAT0 + 699 * 100);
	// The oldest quarter: one of the three full sectors goes
	CHECK(navigate_aprs_trim());
	navigate_poll(now);
	a = aprs_seen();
	CHECK(view().aprs_points == 360 && a.n == 360 && a.first_lat == LAT0 + 699 * 100);
	// A restart keeps them; they read back once a fix gives the clock again
	navigate_flush(now);
	CHECK(restart() && view().aprs_points == 360 && view().set.aprs);
	CHECK(aprs_seen().n == 0);
	nav_fix_t f = fix_at(0, 0, 0, 0);
	feed(&f);
	CHECK(aprs_seen().n == 360);
	// A day on, none is new enough for the map; all of them are still there
	now += 24u * 3600u * 1000u;
	f = fix_at(0, 0, 0, 0);
	feed(&f);
	aprs_seen_t all;
	memset(&all, 0, sizeof all);
	(void)navigate_aprs_each(now, 0, see_aprs, &all);
	CHECK(aprs_seen().n == 0 && view().aprs_points == 360 && all.n == 360);
	// Off: nothing more is logged
	set = view().set;
	set.aprs = false;
	navigate_set_settings(&set);
	navigate_aprs_heard("ZL1ABC", LAT0, LON0, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	CHECK(view().aprs_points == 360);
	// Cleared on their own: the track and the waypoints stay, and a restart doesn't bring them back
	set.aprs = true;
	navigate_set_settings(&set);
	CHECK(wpt_at(0, 0, "HUT") != 0);
	navigate_aprs_heard("ZL1ABC", LAT0, LON0, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	CHECK(aprs_seen().n == 1);
	uint32_t track = view().points;
	navigate_aprs_clear();
	navigate_poll(now);
	CHECK(view().aprs_points == 0 && aprs_seen().n == 0 && view().wpt_count == 1 && view().points == track);
	navigate_flush(now);
	CHECK(restart() && view().aprs_points == 0);
	navigate_aprs_heard("ZL1ABC", LAT0, LON0, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	CHECK(view().aprs_points == 0);	// no clock since the restart
	f = fix_at(0, 0, 0, 0);
	feed(&f);
	navigate_aprs_heard("ZL1ABC", LAT0 + 5, LON0, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	a = aprs_seen();
	CHECK(view().aprs_points == 1 && a.n == 1 && a.first_lat == LAT0 + 5 && a.first_course == NAV_COURSE_NONE);
	// The course sent: in steps of 2 degrees, 360 north as 0
	navigate_aprs_heard("ZL1ABC", LAT0 + 6, LON0, 89, true, now);
	navigate_poll(now);
	CHECK(aprs_seen().first_course == 88);
	navigate_aprs_heard("ZL1ABC", LAT0 + 7, LON0, 360, true, now);
	navigate_poll(now);
	CHECK(aprs_seen().first_course == 0 && view().aprs_points == 3);
	CHECK(sim_flash_violations() == 0);
}

// Heard direct and through digipeaters: both logged, each with how it came; none farther than the most APRS range
// (250 km) from the radio's last fix, which no setting would show
static void test_aprs_ways(void)
{
	sim_flash_create(NAV_ADDR + NAV_SECTORS_APRS * 4096u, &map_aprs);
	CHECK(storage_init());
	CHECK(restart());
	nav_settings_t set = view().set;
	CHECK(set.aprs_range == NAV_APRS_RANGE_DEFAULT && !set.aprs_simplex && !set.aprs_old);
	set.aprs = true;
	navigate_set_settings(&set);
	nav_fix_t f = fix_at(0, 0, 0, 0);
	feed(&f);
	int32_t lat, lon;
	navigate_aprs_heard("ZL1DIR-7", LAT0 + 100, LON0, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	navigate_aprs_heard("ZL2DIG-9", LAT0 + 200, LON0, 90, false, now);
	navigate_poll(now);
	aprs_seen_t a = aprs_seen();
	CHECK(a.n == 2 && a.direct == 1 && !a.first_direct && strcmp(a.first_call, "ZL2DIG-9") == 0 && a.first_course == 90);
	// 245 km north is logged, 255 km is not; nor 255 km east
	nav_move(LAT0, LON0, 0, 2450000, &lat, &lon);
	navigate_aprs_heard("ZL3NEAR-1", lat, lon, NAV_COURSE_NONE, false, now);
	navigate_poll(now);
	nav_move(LAT0, LON0, 0, 2550000, &lat, &lon);
	navigate_aprs_heard("ZL3FAR-1", lat, lon, NAV_COURSE_NONE, false, now);
	navigate_poll(now);
	nav_move(LAT0, LON0, 2550000, 0, &lat, &lon);
	navigate_aprs_heard("ZL3EAST-1", lat, lon, NAV_COURSE_NONE, true, now);
	navigate_poll(now);
	a = aprs_seen();
	CHECK(a.n == 3 && strcmp(a.first_call, "ZL3NEAR-1") == 0 && view().aprs_points == 3);
	// Where the radio was at its last fix decides, gone stale too: 250 km north, 255 km north is 5 km away and 255 km
	// east 357 km
	f = fix_at(0, 250000, 0, 0);
	feed(&f);
	quiet(30);
	CHECK(!view().fix);
	navigate_aprs_heard("ZL3EAST-1", lat, lon, NAV_COURSE_NONE, true, now);
	nav_move(LAT0, LON0, 0, 2550000, &lat, &lon);
	navigate_aprs_heard("ZL3FAR-1", lat, lon, NAV_COURSE_NONE, false, now);
	navigate_poll(now);
	a = aprs_seen();
	CHECK(a.n == 4 && strcmp(a.first_call, "ZL3FAR-1") == 0 && a.direct == 1);
	// Both kinds read back after a restart, with how they came
	navigate_flush(now);
	CHECK(restart());
	f = fix_at(0, 250000, 0, 0);
	feed(&f);
	a = aprs_seen();
	CHECK(a.n == 4 && a.direct == 1 && !a.first_direct);
	CHECK(sim_flash_violations() == 0);
}

static void test_sun(void)
{
	// against the double reference: every 9th day of 2026-2030 at latitudes to 60 degrees and every longitude band
	uint32_t worst = 0;
	int checked = 0;
	for (uint32_t day = 0; day < 5u * 365u; day += 9u) {
		for (int lat = -60; lat <= 60; lat += 15) {
			for (int lon = -180; lon < 180; lon += 45) {
				uint32_t when = utc(2026, 1, 1, 0, 0) + day * 86400u + (uint32_t)((lon + 180) * 97);
				int32_t la = lat * 10000000 + 1234567, lo = lon * 10000000 + 7654321;
				double rr, sr;
				uint32_t r, s2;
				int want = sun_ref(when, la / 1e7, lo / 1e7, &rr, &sr), got = nav_sun_times(when, la, lo, &r, &s2);
				CHECK(want == got);
				if (want != NAV_SUN_OK || got != NAV_SUN_OK)
					continue;
				uint32_t e1 = (uint32_t)fabs(r - rr), e2 = (uint32_t)fabs(s2 - sr);
				worst = e1 > worst ? e1 : worst;
				worst = e2 > worst ? e2 : worst;
				checked++;
			}
		}
	}
	printf("sun: %d days and places, worst %u s from the double reference\n", checked, (unsigned)worst);
	CHECK(checked > 1000 && worst <= 60);
	// Real places, against published times (to the minute): Wellington's longest day 2026 is 15 h 09 min of daylight,
	// its earliest sunrise 05:41 NZDT on December 9, its latest sunset 20:57 NZDT on January 2 (UTC+13)
	const int32_t wlat = -412865000, wlon = 1747762000;
	uint32_t r, s2;
	CHECK(nav_sun_times(utc(2026, 12, 22, 12, 0) - 13u * 3600u, wlat, wlon, &r, &s2) == NAV_SUN_OK);
	CHECK(abs((int32_t)(s2 - r) - (15 * 3600 + 9 * 60)) <= 180);
	CHECK(nav_sun_times(utc(2026, 12, 9, 12, 0) - 13u * 3600u, wlat, wlon, &r, &s2) == NAV_SUN_OK);
	CHECK(abs((int32_t)(r - (utc(2026, 12, 9, 5, 41) - 13u * 3600u))) <= 180);
	CHECK(nav_sun_times(utc(2027, 1, 2, 12, 0) - 13u * 3600u, wlat, wlon, &r, &s2) == NAV_SUN_OK);
	CHECK(abs((int32_t)(s2 - (utc(2027, 1, 2, 20, 57) - 13u * 3600u))) <= 180);
	// Greenwich at the March equinox 2026 (sunrise 06:03, sunset 18:12 UTC)
	CHECK(nav_sun_times(utc(2026, 3, 20, 12, 0), 514769000, 0, &r, &s2) == NAV_SUN_OK);
	CHECK(abs((int32_t)(r - utc(2026, 3, 20, 6, 3))) <= 180 && abs((int32_t)(s2 - utc(2026, 3, 20, 18, 12))) <= 180);
	// Tromso in midwinter: no sunrise; in midsummer: no sunset
	CHECK(nav_sun_times(utc(2026, 12, 21, 11, 0), 696492000, 189553000, &r, &s2) == NAV_SUN_DOWN);
	CHECK(nav_sun_times(utc(2026, 6, 21, 11, 0), 696492000, 189553000, &r, &s2) == NAV_SUN_UP);
	// The day: at 00:30 NZDT the solar day there is still the one before (its mean noon is nearer); the clock's day
	// comes from passing its noon
	uint32_t r2, s3;
	CHECK(nav_sun_times(utc(2026, 12, 21, 0, 30) - 13u * 3600u, wlat, wlon, &r, &s2) == NAV_SUN_OK);
	CHECK(nav_sun_times(utc(2026, 12, 21, 12, 0) - 13u * 3600u, wlat, wlon, &r2, &s3) == NAV_SUN_OK);
	CHECK(r2 - r > 86000u && r2 - r < 86800u && s2 < utc(2026, 12, 21, 0, 30) - 13u * 3600u);
}

// The NZTM2000 grid in double, by another way than the firmware's: Krueger's series in the third flattening (Karney
// 2011, to n^3: under a tenth of a millimeter from PROJ over the country)
static void nztm_ref(double lat, double lon, double *e, double *n)
{
	const double a = 6378137.0, f = 1 / 298.257222101, nn = f / (2 - f), pi = 3.14159265358979323846;
	const double A = a / (1 + nn) * (1 + nn * nn / 4 + nn * nn * nn * nn / 64);
	const double al[3] = { nn / 2 - 2 * nn * nn / 3 + 5 * nn * nn * nn / 16, 13 * nn * nn / 48 - 3 * nn * nn * nn / 5,
			       61 * nn * nn * nn / 240 };
	double phi = lat * pi / 180, lam = (lon - 173.0) * pi / 180, c = 2 * sqrt(nn) / (1 + nn);
	double t = sinh(atanh(sin(phi)) - c * atanh(c * sin(phi)));
	double xi = atan2(t, cos(lam)), eta = atanh(sin(lam) / sqrt(1 + t * t));
	*e = eta;
	*n = xi;
	for (int j = 1; j <= 3; j++) {
		*e += al[j - 1] * cos(2 * j * xi) * sinh(2 * j * eta);
		*n += al[j - 1] * sin(2 * j * xi) * cosh(2 * j * eta);
	}
	*e = 1600000 + 0.9996 * A * *e;
	*n = 10000000 + 0.9996 * A * *n;
}

// New Zealand's grid and clock (nav_nz.h)
static void test_nz(void)
{
	// The grid against the double reference, a point every 0.37 degree of latitude and 0.41 of longitude over the
	// country and the sea round it, out to the 8 degrees from the meridian the grid is given for
	double worst = 0, worst_ni = 0;
	int n = 0;
	for (double lat = -47.5; lat < -34.0; lat += 0.37) {
		for (double lon = 165.1; lon < 180.95; lon += 0.41) {
			int32_t la = (int32_t)floor(lat * 1e7 + 0.5), lo = (int32_t)floor((lon > 180 ? lon - 360 : lon) * 1e7 + 0.5);
			int64_t e, nn;
			double re, rn;
			CHECK(nav_nztm_mm(la, lo, &e, &nn));
			nztm_ref(la / 1e7, lo / 1e7, &re, &rn);
			double d = fmax(fabs((double)e / 1000 - re), fabs((double)nn / 1000 - rn));
			worst = d > worst ? d : worst;
			if (lat > -42.0 && lon > 172.3 && lon < 178.7)
				worst_ni = d > worst_ni ? d : worst_ni;
			n++;
		}
	}
	printf("nztm: %d places, worst %.3f m from the double reference, %.3f m in the North Island\n", n, worst, worst_ni);
	CHECK(n > 1000 && worst <= 0.05 && worst_ni <= 0.01);
	// Places, against PROJ (EPSG:4167 to EPSG:2193) to the millimeter: the simulator's spot on Ruapehu, Auckland,
	// Wellington, Queenstown, Stewart Island, Cape Reinga's coast, East Cape
	static const struct { int32_t lat, lon; double e, n; } at[] = {
		{ -392000000, 1755400000, 1819337.124, 5657954.931 }, { -368485000, 1747633000, 1757209.253, 5920482.809 },
		{ -412865000, 1747762000, 1748735.553, 5427916.479 }, { -450312000, 1686626000, 1258332.205, 5004425.269 },
		{ -469000000, 1681300000, 1229094.668, 4794425.382 }, { -344300000, 1726800000, 1570598.373, 6190118.380 },
		{ -376900000, 1785500000, 2089513.604, 5814058.278 },
	};
	for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
		int64_t e, nn;
		int32_t em, nm;
		CHECK(nav_nztm_mm(at[i].lat, at[i].lon, &e, &nn));
		CHECK(fabs((double)e / 1000 - at[i].e) <= 0.02 && fabs((double)nn / 1000 - at[i].n) <= 0.02);
		CHECK(nav_nztm(at[i].lat, at[i].lon, &em, &nm));
		CHECK(em == (int32_t)floor(at[i].e + 0.5) && nm == (int32_t)floor(at[i].n + 0.5));
	}
	// On the central meridian the easting is the false one; the equator's northing is 10,000 km, so latitude 45 S
	// is that less 0.9996 of the meridian's arc (4,984,944.378 m on GRS80)
	int64_t e, nn;
	CHECK(nav_nztm_mm(-450000000, 1730000000, &e, &nn) && e == 1600000000 && llabs(nn - 5017049600LL) <= 10);
	// East of the date line the longitude wraps: 179.5 W is 7.5 degrees from the meridian, as 180.5 E
	double re, rn;
	nztm_ref(-40.0, 180.5, &re, &rn);
	CHECK(nav_nztm_mm(-400000000, -1795000000, &e, &nn) && fabs((double)e / 1000 - re) <= 0.05);
	// Outside the grid's country: false, and nothing written
	int32_t em = 7, nm = 7;
	CHECK(!nav_nztm(423601000, -710589000, &em, &nm) && em == 7 && nm == 7);	// Boston
	CHECK(!nav_nztm(-338688000, 1512093000, &em, &nm));	// Sydney: 21.8 degrees west of the meridian
	CHECK(!nav_nztm(-240000000, 1750000000, &em, &nm) && !nav_nztm(-560000000, 1750000000, &em, &nm));
	CHECK(!nav_nztm(-400000000, 1649000000, &em, &nm) && !nav_nztm(-400000000, -1789000000, &em, &nm));
	CHECK(nav_nztm(-400000000, 1650000000, &em, &nm) && nav_nztm(-400000000, -1790000000, &em, &nm));

	// The clock: daylight saving ends at 14:00 UTC on the Saturday before April's first Sunday (3:00 back to 2:00)
	// and starts at 14:00 UTC on the Saturday before September's last Sunday (2:00 on to 3:00). The Sundays as
	// published: 2024 April 7 and September 29, 2025 April 6 and September 28, 2026 April 5 and September 27, 2027
	// April 4 and September 26, 2028 (a leap year) April 2 and September 24, 2032 April 4 and September 26
	static const struct { int y, apr, sep; } years[] = {
		{ 2024, 7, 29 }, { 2025, 6, 28 }, { 2026, 5, 27 }, { 2027, 4, 26 }, { 2028, 2, 24 }, { 2032, 4, 26 },
	};
	for (size_t i = 0; i < sizeof years / sizeof years[0]; i++) {
		uint32_t ends = utc(years[i].y, 4, years[i].apr, 0, 0) - 36000u, starts = utc(years[i].y, 9, years[i].sep, 0, 0) - 36000u;
		CHECK(nav_nz_utc_q(ends - 1u) == 52 && nav_nz_utc_q(ends) == 48);
		CHECK(nav_nz_utc_q(starts - 1u) == 48 && nav_nz_utc_q(starts) == 52);
		CHECK(nav_nz_utc_q(utc(years[i].y, 1, 1, 0, 0)) == 52 && nav_nz_utc_q(utc(years[i].y, 12, 31, 23, 59)) == 52);
		CHECK(nav_nz_utc_q(utc(years[i].y, 7, 1, 0, 0)) == 48);
	}
	// Every day of 2000 to 2099 at noon UTC against the rule worked out from the calendar: the first Sunday on or
	// after April 1 and the last on or before September 30 (2000-01-01 was a Saturday)
	int wrong = 0;
	for (int y = 2000; y < 2100; y++) {
		uint32_t apr = utc(y, 4, 1, 0, 0) / 86400u, sep = utc(y, 9, 30, 0, 0) / 86400u;
		while ((apr + 6u) % 7u != 0)
			apr++;
		while ((sep + 6u) % 7u != 0)
			sep--;
		for (uint32_t d = utc(y, 1, 1, 0, 0) / 86400u; d < utc(y + 1, 1, 1, 0, 0) / 86400u; d++)
			wrong += nav_nz_utc_q(d * 86400u + 43200u) != (d < apr || d >= sep ? 52 : 48);
	}
	CHECK(wrong == 0);
}

int main(void)
{
	test_geo();
	test_track();
	test_log_off();
	test_gps_lock();
	test_waypoints();
	test_cuts();
	test_courses();
	test_follow();
	test_tracback();
	test_climb_and_settings();
	test_spacing();
	test_clear_and_trim();
	test_forget();
	test_aprs_log();
	test_aprs_ways();
	test_sun();
	test_nz();
	sim_flash_free();
	printf("navigateTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
