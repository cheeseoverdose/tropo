// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// Navigation, eTrex and Instinct style (docs/spec/navigate.md 6). SCR_NAV has four pages: Map, Pointer, Trip and
// Elevation, turned with Left / Right or the knob (the digits 1-4 go to one). OK marks a waypoint where the radio is (a
// long OK names it first), # opens the navigation menu.
//
// Map: a blank plot centered on the radio, north up or the way it goes up (Track up): the track log as a line,
// waypoints as squares with their names, a course's points joined, a dashed line to the point gone to, the radio as an
// arrow when it moves (a dot when it doesn't), a scale bar; Up / Down zoom, Auto zoom fits the point gone to. 5 pans: 2
// 4 6 8 move a crosshair, OK goes to it, a long OK marks a waypoint there. Pointer: an arrow to the point gone to
// relative to the way the radio moves (it has no compass, so the arrow needs movement; standing still the page gives
// the bearing in degrees), the distance, the bearing, the speed, the time to go and, on a course or TracBack, the way
// and the time to its end. Trip: the trip computer, the daylight left, sunrise and sunset. Elevation: the track's
// profile (the course's while following one), the height, the climb and the descent.
//
// Nothing here keeps the track, the waypoints or the courses: every draw reads them from the flash (ui_svc_nav_*),
// the newest MAP_POINTS points of the track. The waypoint list keeps LIST_MAX slots, nearest first; the course list its
// courses' slots by number; the course open its copy (cs), which each edit writes back whole.
#include "config.h"
#if CONFIG_NAVIGATE
#include <string.h>
#include "ui_nav.h"
#include "ui_svc_aprs.h"
#include "fmt.h"
#include "i18n.h"
#include "navigate/nav_geo.h"
#if CONFIG_NAV_BASEMAP
#include "navigate/basemap.h"
#endif
#if CONFIG_NAV_TOPO
#include "navigate/topo.h"
#endif

enum { PG_MAP, PG_POINTER, PG_TRIP, PG_ELEV, PG_APRS, PG_COUNT };	// APRS with its setting on
static const tr_id_t page_names[PG_COUNT] = { TRN(NAV_TITLE_MAP, "Map"), TRN(NAV_TITLE_POINTER, "Pointer"),
	TRN(NAV_TITLE_TRIP, "Trip"), TRN(NAV_TITLE_ELEVATION, "Elevation"), TRX(WORD_APRS, "APRS") };
static uint8_t page;

// The map's scales: the scale bar's meters at each zoom; the bar is BAR_PX long
static const uint32_t zoom_m[NAV_ZOOM_COUNT] = { 20u, 50u, 100u, 200u, 500u, 1000u, 2000u, 5000u, 10000u, 20000u,
	50000u, 100000u };
#define BAR_PX		64
#define MAP_POINTS	2048u	// the newest track points the map and the profile draw (8 sectors of the log)
#define JOIN_M		200u	// the radio's marker joins the track's newest point when this close
#define ARRIVE_M	20u	// the pointer says "Arrived" this close
#define VMG_MIN_KMH10	5	// slower than 0.5 km/h toward the target: no time to go
#define LIST_MAX	50	// the waypoint list: this many, nearest first (newest first without a fix)
#define PROFILE_MIN_M	40	// the profile's least height range: a flat walk isn't drawn as hills
#define NO_SLOT		0xFFFFu

enum { CONFIRM_CLEAR, CONFIRM_TRIP, CONFIRM_DELETE, CONFIRM_COURSE, CONFIRM_WPTS, CONFIRM_COURSES, CONFIRM_TRACK,
	CONFIRM_ALL, CONFIRM_APRS };
enum { CA_FOLLOW, CA_REVERSE, CA_ADD, CA_RENAME, CA_DELETE, CA_COUNT };	// a course's page: its actions, then its points

static uint32_t err_seen;		// the failures already told (nav_view_t.error_serial)
static char name_buf[NAV_NAME_LEN + 1];	// the name editor's text (a new waypoint's, a rename's)
static uint16_t name_number;		// ... the waypoint a rename is for
static uint16_t confirm_number;		// the waypoint or course Delete asks about
static int16_t heading_last = -1;	// Track up: the way the radio last went (standing still keeps it)
static uint8_t zoom_shown = NAV_ZOOM_DEFAULT;	// the scale the map drew at last (Auto's choice)
static bool panning;			// the map moved off the radio (2 4 6 8), north up, a crosshair at its center: until 5
static int32_t pan_lat, pan_lon;	// ... where it is
static char pan_name[NAV_NAME_LEN + 1];	// ... a place another screen showed there (ui_navigate_show): its name by
					// the crosshair, and OK's point and long OK's waypoint named after it, until it moves

// The heard map: the map opened on a station heard (ui_navigate_show), a navigation screen of its own on the stack
// with this arg. Only it shows the other stations heard on APRS; the navigation map never does (docs/spec/navigate.md
// 5). The navigation map's page and place wait under it, and are back when a navigation map is on top again
#define NAV_ARG_HEARD	2u
static struct {
	bool held;
	bool panning;
	uint8_t page;
	int32_t lat, lon;
} nav_under;

// The course open (its page, a point's actions, the waypoint picker): its copy, written back whole by each edit, and
// where its waypoints are (navigate_wpt_at slots, NO_SLOT for one not found)
static nav_course_t cs;
static bool cs_ok;
static bool cs_keep;			// cs is newer than the flash (made or changed here): the page keeps it on enter
static uint16_t cs_slot[NAV_COURSE_POINTS];
static uint32_t cs_mapped_ms;		// when cs_slot was worked out

// --- Text ---

static void sb_dist(sbuf_t *b, uint32_t m)
{
	if (m < 1000u) {
		sb_u32(b, m, 1);
		sb_str(b, " m");
	} else if (m < 10000u) {
		uint32_t c = (m + 5u) / 10u;
		sb_u32(b, c / 100u, 1);
		sb_chr(b, '.');
		sb_u32(b, c % 100u, 2);
		sb_str(b, " km");
	} else if (m < 100000u) {
		uint32_t d = (m + 50u) / 100u;
		sb_u32(b, d / 10u, 1);
		sb_chr(b, '.');
		sb_u32(b, d % 10u, 1);
		sb_str(b, " km");
	} else {
		sb_u32(b, (m + 500u) / 1000u, 1);
		sb_str(b, " km");
	}
}

// h:mm:ss, or m:ss under an hour
static void sb_hms(sbuf_t *b, uint32_t s)
{
	if (s >= 3600u) {
		sb_u32(b, s / 3600u, 1);
		sb_chr(b, ':');
		sb_u32(b, s / 60u % 60u, 2);
	} else {
		sb_u32(b, s / 60u, 1);
	}
	sb_chr(b, ':');
	sb_u32(b, s % 60u, 2);
}

// h:mm (a time of the day, or how long to or since one)
static void sb_hm(sbuf_t *b, uint32_t s)
{
	sb_u32(b, s / 3600u, 1);
	sb_chr(b, ':');
	sb_u32(b, s / 60u % 60u, 2);
}

// A bearing or heading (true, 0..359) from the north set (Settings: true, or magnetic with the variation given)
static uint16_t north_deg(const nav_view_t *v, uint32_t deg)
{
	return v->set.magnetic ? (uint16_t)((deg + 720u - (uint32_t)(int32_t)v->set.variation) % 360u) :
				 (uint16_t)(deg % 360u);
}

// 313 degrees and the compass point: "313\xb0 NW", from magnetic north "291\xb0M NW"
static void sb_deg(sbuf_t *b, const nav_view_t *v, uint16_t deg)
{
	deg = north_deg(v, deg);
	sb_u32(b, deg, 1);
	sb_chr(b, '\xb0');
	if (v->set.magnetic)
		sb_chr(b, 'M');
	sb_chr(b, ' ');
	sb_compass(b, deg);
}

static void sb_kmh(sbuf_t *b, uint32_t kmh)
{
	sb_u32(b, kmh, 1);
	sb_str(b, " km/h");
}

// A speed in tenths of a km/h: "3.8 km/h"
static void sb_kmh10(sbuf_t *b, uint32_t kmh10)
{
	sb_u32(b, kmh10 / 10u, 1);
	sb_chr(b, '.');
	sb_u32(b, kmh10 % 10u, 1);
	sb_str(b, " km/h");
}

static void sb_alt(sbuf_t *b, int32_t alt)
{
	if (alt == NAV_ALT_NONE) {
		sb_str(b, "--");
		return;
	}
	sb_i32(b, alt);
	sb_str(b, " m");
}

// The point gone to, as the map's header and the pointer name it: a course's point with its place ("HUT 3/5"),
// TracBack, or "No target"
static void sb_target(sbuf_t *b, const nav_view_t *v)
{
	switch (v->target.kind) {
	case NAV_TARGET_NONE:
		sb_str(b, TR(NAV_BODY_NO_TARGET, "No target"));
		break;
	case NAV_TARGET_TRACBACK:
		sb_str(b, TR(NAV_NAME_TRACBACK, "TracBack"));
		break;
	default:
		sb_str(b, v->target.name);
		if (v->target.kind == NAV_TARGET_COURSE) {
			sb_chr(b, ' ');
			sb_u32(b, v->target.leg + 1u, 1);
			sb_chr(b, '/');
			sb_u32(b, v->target.legs, 1);
		}
		break;
	}
}

static const char *error_text(uint8_t e)
{
	switch (e) {
	case NAV_ERR_NO_FIX: return TR(NAV_WHY_NO_FIX, "No GPS fix yet");
	case NAV_ERR_FULL: return TR(NAV_WHY_FULL, "Waypoints full");
	case NAV_ERR_COURSES_FULL: return TR(NAV_WHY_COURSES_FULL, "Courses full");
	case NAV_ERR_BUSY: return TR(NAV_WHY_BUSY, "Busy, try again");
	case NAV_ERR_NOT_FOUND: return TR(NAV_WHY_NOT_FOUND, "Waypoint not found");
	case NAV_ERR_OFF: return TR(NAV_WHY_NO_STORAGE, "No navigation storage");
	default: return TR(NAV_WHY_STORAGE_FAILED, "Navigation storage failed");
	}
}

static void toast_error(uint8_t e)
{
	ui_toast(error_text(e));
}

// A toast of two parts ("Going to " HUT)
static void toast2(const char *a, const char *b)
{
	static char t[24 + NAV_NAME_LEN];
	sbuf_t s;
	sb_init(&s, t, sizeof t);
	sb_str(&s, a);
	sb_str(&s, b);
	ui_toast(t);
}

// --- Marking ---

// A Mark's request made (n: its number, 0 when it failed): the toast
static void mark_done(uint16_t n, const char *name)
{
	nav_view_t v;
	ui_svc_nav_view(&v);
	err_seen = v.error_serial;	// told here, not again by the tick
	if (n == 0) {
		toast_error(v.last_error);
		return;
	}
	char num[8];
	sbuf_t b;
	sb_init(&b, num, sizeof num);
	sb_u32(&b, n, 3);
	toast2(TR(NAV_TOAST_MARKED, "Marked "), name != NULL && name[0] != '\0' ? name : num);
}

static void mark(const char *name)
{
	mark_done(ui_svc_nav_mark(name), name);
}

#if CONFIG_CHANNEL_EDIT
static void named(void)
{
	if (name_buf[0] != '\0')
		mark(name_buf);
}
#endif

// A long OK: the name first (the name editor), then the mark
static void mark_named(void)
{
#if CONFIG_CHANNEL_EDIT
	nav_view_t v;
	ui_svc_nav_view(&v);
	if (!v.fix) {
		toast_error(v.ready ? NAV_ERR_NO_FIX : NAV_ERR_OFF);
		return;
	}
	name_buf[0] = '\0';
	ui_menus_name_text(name_buf, NAV_NAME_LEN, named);
#else
	mark(NULL);
#endif
}

void ui_navigate_mark_key(void)
{
	mark(NULL);
}

// Back to the navigation pages on page pg: down the stack to them, or onto it when they aren't there
static void open_page(uint8_t pg)
{
	while (ui_depth() > 0 && ui_frame()->scr != SCR_NAV)
		ui_pop();
	page = pg;
	if (ui_frame()->scr != SCR_NAV)
		ui_push(SCR_NAV, 1);	// arg 1: keep the page set here
	ui_dirty();
}

// A screen in place of the one on top. The menu's choices and a waypoint's or course's actions open this way, so they
// are never more than two levels over the pages (the UI keeps five: ui_app.c UI_STACK_MAX)
static void replace(uint8_t scr, uint16_t arg)
{
	ui_pop();
	ui_push(scr, arg);
}

// The page dir from pg: the APRS page only with its setting on
static uint8_t page_step(uint8_t pg, int dir)
{
	nav_view_t v;
	ui_svc_nav_view(&v);
	do {
		pg = (uint8_t)((pg + PG_COUNT + dir) % PG_COUNT);
	} while (pg == PG_APRS && !v.set.aprs);
	return pg;
}

// The Map key: the next page on the navigation pages, back down to them from their menus, else the map on top
void ui_navigate_map_key(void)
{
	uint8_t s = ui_frame()->scr;
	if (s == SCR_NAV) {
		page = page_step(page, 1);
		ui_dirty();
	} else if (s > SCR_NAV && s <= SCR_NAV_CONFIRM) {
		open_page(PG_MAP);
	} else {
		page = PG_MAP;
		ui_push(SCR_NAV, 1);
	}
}

// A course's next point, its end, the end of TracBack: told wherever the radio is (TracBack's every next point, 60 m
// on, is not)
static void leg_toast(const nav_view_t *v)
{
	if (v->target.kind == NAV_TARGET_COURSE && !v->target.done)
		toast2(TR(NAV_TOAST_NEXT, "Next: "), v->target.name);
	else if (v->target.kind == NAV_TARGET_COURSE)
		ui_toast(TR(NAV_TOAST_COURSE_END, "End of the course"));
	else if (v->target.kind == NAV_TARGET_TRACBACK && v->target.done)
		ui_toast(TR(NAV_TOAST_TRACBACK_END, "Back at the start"));
	else
		return;
	ui_svc_beep(UI_BEEP_MESSAGE);
}

// Memory nearly full: the track log at 99% of what it holds (from then on its oldest points are written over), or the
// waypoints at 99% (495 of 500: marking stops at 500). The alert comes once a power-on for each, and again only after
// it went under
static bool told_track, told_wpts, told_aprs;
static bool map_was_on;	// the map page was on top at the last tick

static bool track_nearly_full(const nav_view_t *v)
{
	return v->ready && v->capacity > 0 && (uint64_t)v->points * 100u >= (uint64_t)v->capacity * 99u;
}

static bool wpts_nearly_full(const nav_view_t *v)
{
	return v->ready && v->wpt_count >= NAV_WPT_MAX - NAV_WPT_MAX / 100u;
}

// Other stations' APRS tracks (2.5): their own ring, written over as the track is
static bool aprs_nearly_full(const nav_view_t *v)
{
	return v->ready && v->aprs_capacity > 0 && (uint64_t)v->aprs_points * 100u >= (uint64_t)v->aprs_capacity * 99u;
}

// The contour lines wait while the map is moved (docs/spec/navigate.md 9.4): a key that pans or zooms it has it drawn
// at once without them, and they come back TOPO_SETTLE_MS after the last such key. Reading the height file is most of
// a redraw's time, so a run of presses or a held key isn't slowed by it, and the lines are drawn once where it stops
#if CONFIG_NAV_TOPO
#define TOPO_SETTLE_MS	300u
static bool topo_waiting;	// a key moved the map: the lines wait
static uint32_t topo_moved_ms;	// ... the last such key
#endif

static void map_moved(void)
{
#if CONFIG_NAV_TOPO
	topo_waiting = true;
	topo_moved_ms = ui_st.now_ms;
#endif
}

void ui_navigate_reset(void)
{
	told_track = told_wpts = told_aprs = false;
	map_was_on = panning = false;
	pan_name[0] = '\0';
	nav_under.held = false;
#if CONFIG_NAV_TOPO
	topo_waiting = false;
#endif
}

static bool heard_map(void)
{
	return ui_frame()->scr == SCR_NAV && ui_frame()->arg == NAV_ARG_HEARD;
}

// A navigation map on top again after a heard map: its page and place as they were before it
static void heard_done(void)
{
	if (!nav_under.held || ui_frame()->scr != SCR_NAV || ui_frame()->arg == NAV_ARG_HEARD)
		return;
	nav_under.held = false;
	panning = nav_under.panning;
	pan_lat = nav_under.lat;
	pan_lon = nav_under.lon;
	page = nav_under.page;
	pan_name[0] = '\0';
	map_moved();
}

// The heard map over the screen on top (Back goes back to it), on a place that screen shows: a station heard, from its
// page in Tools > APRS > Stations heard. North up with the crosshair on it and its name beside, as if panned there:
// 5 puts the map back on the radio, OK goes to the place, a long OK marks it, both named after it
void ui_navigate_show(int32_t lat, int32_t lon, const char *name)
{
	if (!nav_under.held) {	// (one heard map after another: the navigation map's is kept already)
		nav_under.held = true;
		nav_under.panning = panning;
		nav_under.page = page;
		nav_under.lat = pan_lat;
		nav_under.lon = pan_lon;
	}
	pan_lat = lat;
	pan_lon = lon;
	panning = true;
	str_copy(pan_name, sizeof pan_name, name != NULL ? name : "");
	map_moved();
	page = PG_MAP;
	map_was_on = true;	// asked for: no reminder that the map is off the radio
	ui_push(SCR_NAV, NAV_ARG_HEARD);
}

static bool map_center(const nav_view_t *v, int32_t *lat, int32_t *lon);

// The heard map put on the station heard before the one it shows (dir 1: the next in Stations heard, newest first;
// -1: the one before), of those that sent a position, round and round: the crosshair on it, its callsign beside.
// False with no such station
static bool heard_step(int dir)
{
	aprs_station_t s;
	int n = (int)ui_svc_aprs_station_count(), cur = -1;
	for (int k = 0; k < n && panning && pan_name[0] && cur < 0; k++)
		if (ui_svc_aprs_station((uint8_t)k, &s) && strcmp(s.call, pan_name) == 0)
			cur = k;
	for (int t = 1; t <= n; t++) {
		int i = cur < 0 ? (dir > 0 ? t - 1 : n - t) : ((cur + dir * t) % n + n) % n;
		if (!ui_svc_aprs_station((uint8_t)i, &s) || !s.has_pos)
			continue;
		pan_lat = s.lat;
		pan_lon = s.lon;
		panning = true;
		str_copy(pan_name, sizeof pan_name, s.call);
		map_moved();
		ui_dirty();
		return true;
	}
	return false;
}

// The APRS map (Tools > APRS > APRS map): the heard map on the radio, the stations heard round it; with no position
// of the radio's own, on the station heard last that sent one. On it 1 and 3 step through the stations (heard_step)
void ui_navigate_show_heard(void)
{
	nav_view_t v;
	int32_t lat, lon;
	ui_svc_nav_view(&v);
	if (!nav_under.held) {
		nav_under.held = true;
		nav_under.panning = panning;
		nav_under.page = page;
		nav_under.lat = pan_lat;
		nav_under.lon = pan_lon;
	}
	panning = false;
	pan_name[0] = '\0';
	page = PG_MAP;
	if (!(v.ready && map_center(&v, &lat, &lon)))
		(void)heard_step(1);
	map_moved();
	map_was_on = true;
	ui_push(SCR_NAV, NAV_ARG_HEARD);
}

bool ui_navigate_tick(void)
{
	static uint32_t serial_seen, leg_seen;
	static bool leg_known;
	nav_view_t v;
	ui_svc_nav_view(&v);
	if (v.error_serial != err_seen) {
		err_seen = v.error_serial;
		if (v.last_error != NAV_OK)
			toast_error(v.last_error);
	}
	if (!leg_known || v.leg_serial != leg_seen) {
		if (leg_known)
			leg_toast(&v);
		leg_known = true;
		leg_seen = v.leg_serial;
	}
	if (v.fix && v.moving && v.pos.course != NAV_COURSE_NONE)
		heading_last = (int16_t)v.pos.course;
	heard_done();
	// Back on a map that was left moved: a moment's reminder that it isn't on the radio
	bool on_map = ui_frame()->scr == SCR_NAV && page == PG_MAP, redraw = false;
#if CONFIG_NAV_TOPO
	// the map has stood still since a key moved it: drawn again, with its contour lines
	if (topo_waiting && ui_st.now_ms - topo_moved_ms >= TOPO_SETTLE_MS) {
		topo_waiting = false;
		redraw = on_map;
	}
#endif
	if (on_map && !map_was_on && panning)
		ui_toast(TR(NAV_TOAST_RECENTER, "5 to recenter"));
	map_was_on = on_map;
	bool full_track = track_nearly_full(&v), full_wpts = wpts_nearly_full(&v), full_aprs = aprs_nearly_full(&v);
	told_track = told_track && full_track;
	told_wpts = told_wpts && full_wpts;
	told_aprs = told_aprs && full_aprs;
	// on top of what is open, not too deep: it waits for the way back up (the stack keeps six levels)
	if (((full_track && !told_track) || (full_wpts && !told_wpts) || (full_aprs && !told_aprs)) && ui_depth() <= 3) {
		told_track = told_track || full_track;
		told_wpts = told_wpts || full_wpts;
		told_aprs = told_aprs || full_aprs;
		ui_push(SCR_NAV_FULL, 0);
		ui_svc_beep(UI_BEEP_MESSAGE);
		return true;
	}
	if (v.serial == serial_seen)
		return redraw;
	serial_seen = v.serial;
	uint8_t s = ui_frame()->scr;
	return redraw || (s >= SCR_NAV && s <= SCR_NAV_CONFIRM);
}

// --- Drawing ---

static bool light_bg(void)
{
	return ((ui_col.bg >> 5) & 0x3Fu) > 0x20u;
}

static bool plain(void)
{
	return !CONFIG_UI_COLOR || gfx_bpp() == 1 || ui_theme_get() == UI_THEME_NIGHT;
}

// The track and the waypoints in colors of their own; each is also its own shape (a line, a square: P5)
static color_t track_color(void)
{
	return plain() ? ui_col.fg : light_bg() ? RGB565(0x00, 0x80, 0x60) : RGB565(0x30, 0xC8, 0xA0);
}

static color_t wpt_color(void)
{
	return plain() ? ui_col.fg : light_bg() ? RGB565(0xC0, 0x40, 0x18) : RGB565(0xF0, 0x80, 0x50);
}

// The plot (inclusive), for the line clipping; gfx_clip holds the pixels to it too
static int32_t clip_x0, clip_y0, clip_x1, clip_y1;

// Under a name on the map (a waypoint's, a peak's, a hut's, a spot height): with contour lines drawn under the map,
// a plate of the background a pixel wider each side, as the APRS stations' callsigns always have: the lines would
// run through its letters. The name is drawn by its caller, not from here: a text's call chain is the UI task's
// deepest, and this would be one more frame on it
static bool name_plates;

static void map_plate(const font_t *f, int x, int y, int w)
{
	if (name_plates)
		gfx_fill(x - 1, y, w + 2, f->h, ui_col.bg);
}

static int outcode(int32_t x, int32_t y)
{
	return (x < clip_x0 ? 1 : x > clip_x1 ? 2 : 0) | (y < clip_y0 ? 4 : y > clip_y1 ? 8 : 0);
}

// The part of a segment inside the plot (Cohen-Sutherland); false when none. Far ends cost nothing
static bool clip_seg(int32_t *x0, int32_t *y0, int32_t *x1, int32_t *y1)
{
	int c0 = outcode(*x0, *y0), c1 = outcode(*x1, *y1);
	for (int guard = 0; guard < 8; guard++) {
		if ((c0 | c1) == 0)
			return true;
		if ((c0 & c1) != 0)
			return false;
		int c = c0 != 0 ? c0 : c1;
		int64_t dx = (int64_t)*x1 - *x0, dy = (int64_t)*y1 - *y0, x, y;
		if (c & 8) {
			y = clip_y1;
			x = *x0 + dx * (y - *y0) / dy;
		} else if (c & 4) {
			y = clip_y0;
			x = *x0 + dx * (y - *y0) / dy;
		} else if (c & 2) {
			x = clip_x1;
			y = *y0 + dy * (x - *x0) / dx;
		} else {
			x = clip_x0;
			y = *y0 + dy * (x - *x0) / dx;
		}
		if (c == c0) {
			*x0 = (int32_t)x;
			*y0 = (int32_t)y;
			c0 = outcode(*x0, *y0);
		} else {
			*x1 = (int32_t)x;
			*y1 = (int32_t)y;
			c1 = outcode(*x1, *y1);
		}
	}
	return false;
}

// A line, clipped to the plot: solid (dash 0), or dashes and gaps of dash pixels (2 or 4); bold, two pixels wide
// (the pixel beside each, below it on a line more across than up and down, else right of it)
static void seg_w(int32_t x0, int32_t y0, int32_t x1, int32_t y1, color_t c, uint8_t dash, bool bold)
{
	if (!clip_seg(&x0, &y0, &x1, &y1))
		return;
	int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
	int32_t dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
	int32_t err = dx + dy;
	const int bx = bold && dx < -dy ? 1 : 0, by = bold && dx >= -dy ? 1 : 0;
	for (uint32_t n = 0;; n++) {
		if (dash == 0 || (n & dash) == 0) {
			gfx_pixel((int)x0, (int)y0, c);
			if (bold && x0 + bx <= clip_x1 && y0 + by <= clip_y1)
				gfx_pixel((int)x0 + bx, (int)y0 + by, c);
		}
		if (x0 == x1 && y0 == y1)
			break;
		int32_t e2 = 2 * err;
		if (e2 >= dy) {
			err += dy;
			x0 += sx;
		}
		if (e2 <= dx) {
			err += dx;
			y0 += sy;
		}
	}
}

static void seg(int32_t x0, int32_t y0, int32_t x1, int32_t y1, color_t c, uint8_t dash)
{
	seg_w(x0, y0, x1, y1, c, dash, false);
}

static int edge_x(int xa, int ya, int xb, int yb, int y)
{
	return yb == ya ? xa : xa + (xb - xa) * (y - ya) / (yb - ya);
}

static void tri(int x0, int y0, int x1, int y1, int x2, int y2, color_t c)
{
	int t;
#define SWAP(a, b) do { t = a; a = b; b = t; } while (0)
	if (y1 < y0) { SWAP(x0, x1); SWAP(y0, y1); }
	if (y2 < y0) { SWAP(x0, x2); SWAP(y0, y2); }
	if (y2 < y1) { SWAP(x1, x2); SWAP(y1, y2); }
#undef SWAP
	for (int y = y0; y <= y2; y++) {
		int xa = edge_x(x0, y0, x2, y2, y);
		int xb = y < y1 ? edge_x(x0, y0, x1, y1, y) : edge_x(x1, y1, x2, y2, y);
		if (xa > xb) {
			int s = xa;
			xa = xb;
			xb = s;
		}
		gfx_hline(xa, y, xb - xa + 1, c);
	}
}

// (dx, dy) turned deg clockwise about (cx, cy), on the screen (y down)
static void turn(int cx, int cy, int dx, int dy, int deg, int *x, int *y)
{
	int32_t c = nav_cos_q14(deg), s = nav_sin_q14(deg);
	*x = cx + (int)((dx * c - dy * s) / 16384);
	*y = cy + (int)((dx * s + dy * c) / 16384);
}

// A filled arrow of length 2 r through (cx, cy), pointing deg clockwise from up
static void arrow(int cx, int cy, int r, int deg, color_t c)
{
	int hw = r / 2, hl = r * 2 / 3, sw = r / 6 > 1 ? r / 6 : 1;
	int tx, ty, lx, ly, rx, ry, a, b, d, e;
	turn(cx, cy, 0, -r, deg, &tx, &ty);			// the tip
	turn(cx, cy, -hw, -r + hl, deg, &lx, &ly);		// the head's corners
	turn(cx, cy, hw, -r + hl, deg, &rx, &ry);
	tri(tx, ty, lx, ly, rx, ry, c);
	turn(cx, cy, -sw, -r + hl, deg, &a, &b);		// the shaft
	turn(cx, cy, sw, -r + hl, deg, &d, &e);
	int fx, fy, gx, gy;
	turn(cx, cy, -sw, r, deg, &fx, &fy);
	turn(cx, cy, sw, r, deg, &gx, &gy);
	tri(a, b, d, e, fx, fy, c);
	tri(d, e, gx, gy, fx, fy, c);
}

static void circle(int cx, int cy, int r, color_t c)
{
	int x = r, y = 0, err = 1 - r;
	while (x >= y) {
		gfx_pixel(cx + x, cy + y, c); gfx_pixel(cx - x, cy + y, c);
		gfx_pixel(cx + x, cy - y, c); gfx_pixel(cx - x, cy - y, c);
		gfx_pixel(cx + y, cy + x, c); gfx_pixel(cx - y, cy + x, c);
		gfx_pixel(cx + y, cy - x, c); gfx_pixel(cx - y, cy - x, c);
		y++;
		if (err < 0) {
			err += 2 * y + 1;
		} else {
			x--;
			err += 2 * (y - x) + 1;
		}
	}
}

static void disc(int cx, int cy, int r, color_t c)
{
	int dx = r;
	for (int dy = 0; dy <= r; dy++) {
		while (dx * dx + dy * dy > r * r + r)
			dx--;
		gfx_hline(cx - dx, cy + dy, 2 * dx + 1, c);
		gfx_hline(cx - dx, cy - dy, 2 * dx + 1, c);
	}
}

typedef struct {
	int32_t lat, lon;	// the plot's center
	int32_t cx, cy;		// ... on the screen
	uint32_t bar_m;		// the scale: BAR_PX is this many meters
	int32_t rc, rs;		// the plot turned (Track up): cos and sin of the heading x 16384
} proj_t;

static int32_t px_of(int64_t dm, uint32_t bar_m)
{
	int64_t den = (int64_t)bar_m * 10;
	int64_t v = dm * BAR_PX;
	v = (v >= 0 ? v + den / 2 : v - den / 2) / den;
	return v > 100000 ? 100000 : v < -100000 ? -100000 : (int32_t)v;
}

static void project(const proj_t *pj, int32_t lat, int32_t lon, int32_t *x, int32_t *y)
{
	int32_t e, n;
	nav_offset_dm(pj->lat, pj->lon, lat, lon, &e, &n);
	// turned by the heading: what lies ahead goes up
	int64_t e2 = ((int64_t)e * pj->rc - (int64_t)n * pj->rs) / 16384;
	int64_t n2 = ((int64_t)e * pj->rs + (int64_t)n * pj->rc) / 16384;
	*x = pj->cx + px_of(e2, pj->bar_m);
	*y = pj->cy - px_of(n2, pj->bar_m);
}

typedef struct {
	const proj_t *pj;
	color_t c;
	bool have, seg_start;	// the point before (newer) and whether it starts a segment
	int32_t x, y;
	bool newest_ok;		// the newest point, for the line to the radio
	nav_point_t newest;
} trk_draw_t;

static bool trk_draw(const nav_point_t *p, void *ctx)
{
	trk_draw_t *t = ctx;
	int32_t x, y;
	project(t->pj, p->lat, p->lon, &x, &y);
	if (!t->newest_ok) {
		t->newest_ok = true;
		t->newest = *p;
	}
	if (t->have && !t->seg_start) {
		seg(t->x, t->y, x, y, t->c, 0);
		seg(t->x + 1, t->y, x + 1, y, t->c, 0);	// two pixels wide: it shows in sunlight
	}
	t->have = true;
	t->seg_start = p->seg_start;
	t->x = x;
	t->y = y;
	return true;
}

// A course's points joined, in the order gone to
typedef struct {
	const proj_t *pj;
	bool have;
	int32_t x, y;
} route_draw_t;

static bool route_draw(int32_t lat, int32_t lon, int16_t alt, void *ctx)
{
	route_draw_t *r = ctx;
	(void)alt;
	int32_t x, y;
	project(r->pj, lat, lon, &x, &y);
	if (r->have)
		seg(r->x, r->y, x, y, wpt_color(), 0);
	r->have = true;
	r->x = x;
	r->y = y;
	return true;
}

// The map's texts, so a waypoint's name never lands on another text: what is taken, a name only where it is free
#define TAKEN_MAX	24
static struct {
	int16_t x, y, w, h;
} taken[TAKEN_MAX];
static uint8_t n_taken;

// Whether a box meets none of the first n places taken
static bool untaken_n(int x, int y, int w, int h, uint8_t n)
{
	for (uint8_t i = 0; i < n; i++) {
		if (x < taken[i].x + taken[i].w && taken[i].x < x + w && y < taken[i].y + taken[i].h && taken[i].y < y + h)
			return false;
	}
	return true;
}

static bool take(int x, int y, int w, int h)
{
	if (x < clip_x0 || y < clip_y0 || x + w > clip_x1 + 1 || y + h > clip_y1 + 1 || n_taken == TAKEN_MAX ||
	    !untaken_n(x, y, w, h, n_taken))
		return false;
	taken[n_taken].x = (int16_t)x;
	taken[n_taken].y = (int16_t)y;
	taken[n_taken].w = (int16_t)w;
	taken[n_taken].h = (int16_t)h;
	n_taken++;
	return true;
}

// A place no name may cover (the radio's marker, the crosshair), whatever else is there
static void keep_clear(int x, int y, int w, int h)
{
	if (n_taken == TAKEN_MAX)
		return;
	taken[n_taken].x = (int16_t)x;
	taken[n_taken].y = (int16_t)y;
	taken[n_taken].w = (int16_t)w;
	taken[n_taken].h = (int16_t)h;
	n_taken++;
}

typedef struct {
	const proj_t *pj;
	const nav_target_t *t;
	color_t c;
	bool labels;	// the second pass: the names, over every square (a square drawn after a name would cut it)
} wpt_draw_t;

static bool wpt_draw(const nav_wpt_t *w, void *ctx)
{
	const wpt_draw_t *d = ctx;
	int32_t x, y;
	project(d->pj, w->lat, w->lon, &x, &y);
	if (x < clip_x0 - 4 || x > clip_x1 + 4 || y < clip_y0 - 4 || y > clip_y1 + 4)
		return true;
	// the one gone to: a waypoint's number, a course's point where it is
	bool hl = (d->t->kind == NAV_TARGET_WPT && w->number == d->t->number) ||
		  (d->t->kind == NAV_TARGET_COURSE && w->lat == d->t->lat && w->lon == d->t->lon);
	int s = hl ? 4 : 3;
	if (!d->labels) {
		// every waypoint is a square, whatever symbol byte it was stored with (navigate.h)
		gfx_fill((int)x - s, (int)y - s, 2 * s + 1, 2 * s + 1, d->c);
		if (hl)
			gfx_rect((int)x - s - 2, (int)y - s - 2, 2 * s + 5, 2 * s + 5, d->c);
		return true;
	}
	// The name to the right, the left, above or below, where no other text is
	const font_t *f = ui_layout.tiny;
	int tw = gfx_text_width(f, w->name), cx = (int)x, cy = (int)y;
	for (int k = 0; k < 4; k++) {
		int lx = k == 0 ? cx + s + 3 : k == 1 ? cx - s - 3 - tw : cx - tw / 2;
		int ly = k < 2 ? cy - f->h / 2 : k == 2 ? cy - s - 2 - f->h : cy + s + 2;
		if (take(lx, ly, tw, f->h)) {
			map_plate(f, lx, ly, tw);
			gfx_text(f, lx, ly, w->name, ui_col.fg);
			break;
		}
	}
	return true;
}

// --- Other stations heard on APRS (the setting on, docs/spec/navigate.md 2.5): their tracks and where they are now on
// the map, and a page of arrows to them; the last day's, as the log reads them back (all of it with Old APRS tracks).
// Those shown are as the settings say: heard direct only (APRS heard: Simplex) or through digipeaters too, and each
// station by its newest such position, within APRS range of the radio ---

#define APRS_SHOWN	16	// stations shown, on the map and on their page; the rest left out
#define APRS_OUT	48	// stations left out (out of range, or no room) remembered, so their older positions are too

static uint32_t aprs_back_s(const nav_view_t *v)
{
	return v->set.aprs_old ? 0u : NAV_APRS_SHOW_S;
}

static color_t aprs_color(void)
{
	return plain() ? ui_col.fg : light_bg() ? RGB565(0x90, 0x20, 0xB0) : RGB565(0xE0, 0x70, 0xF0);
}

static uint16_t call_hash(const char *s)
{
	uint16_t h = 5381u;
	while (*s != '\0')
		h = (uint16_t)(h * 33u + (uint8_t)*s++);
	return h;
}

// The stations met in a pass through the log, newest first: in RAM, not on the UI task's stack (the map's two passes
// and the page each start it again)
static struct {
	int32_t lat, lon;	// the radio's last fix
	uint32_t range_m;
	bool simplex;
	uint8_t n, n_out;
	uint16_t shown[APRS_SHOWN], out[APRS_OUT];	// their callsigns' hashes
} pick;

static void pick_start(const nav_view_t *v)
{
	memset(&pick, 0, sizeof pick);
	pick.lat = v->pos.lat;
	pick.lon = v->pos.lon;
	pick.range_m = v->set.aprs_range * NAV_APRS_RANGE_STEP_M;
	pick.simplex = v->set.aprs_simplex;
}

// Which of the stations shown a position is of (*newest: the first met of it), or APRS_SHOWN: one left out. A station
// met first is shown when its newest position is in range and there is room; once APRS_OUT are left out, no more are
// taken (an older position of one not remembered must not stand for where it is now)
static uint8_t pick_station(const nav_aprs_pt_t *p, bool *newest)
{
	*newest = false;
	if (pick.simplex && !p->direct)
		return APRS_SHOWN;	// through a digipeater
	uint16_t h = call_hash(p->call);
	for (uint8_t i = 0; i < pick.n; i++) {
		if (pick.shown[i] == h)
			return i;
	}
	for (uint8_t i = 0; i < pick.n_out; i++) {
		if (pick.out[i] == h)
			return APRS_SHOWN;
	}
	if (pick.n_out == APRS_OUT)
		return APRS_SHOWN;
	if (pick.n < APRS_SHOWN && nav_distance_m(pick.lat, pick.lon, p->lat, p->lon) <= pick.range_m) {
		*newest = true;
		pick.shown[pick.n] = h;
		return pick.n++;
	}
	pick.out[pick.n_out++] = h;
	return APRS_SHOWN;
}

// The map's passes: each station's newer point on the plot; in the second, its newest on the plot, its arrow's way and
// its callsign, all drawn once the log has been read
static struct {
	const proj_t *pj;
	color_t c;
	int rot;		// the plot's turn (Track up), degrees
	bool labels;		// the second pass: where each is now and its callsign, over the waypoints, before their names
	uint16_t pending;	// bits: a station's newest position waits for an older one to give its direction
	uint16_t here;		// bits: its newest position is on the plot
	int32_t x[APRS_SHOWN], y[APRS_SHOWN];
	int16_t nx[APRS_SHOWN], ny[APRS_SHOWN];	// the newest position
	int16_t deg[APRS_SHOWN];	// its arrow's way on the screen (0 up), -1 none: a dot
	char call[APRS_SHOWN][NAV_APRS_CALL_LEN + 1];
} ad;

// The callsigns placed on the last map drawn, in the order they were placed, and the place each took (aprs_names):
// the next map places them in that order, each where it was first. Read in the log's order, newest heard first, the
// names would move round whenever another station was heard
static struct {
	uint16_t hash;
	uint8_t k;
} aprs_placed[APRS_SHOWN];
static uint8_t n_aprs_placed;

// Another station where it is now: an arrow the way it goes (deg on the screen, 0 up), smaller than the radio's own
static void station_arrow(int x, int y, int deg, color_t c)
{
	int tx, ty, lx, ly, rx, ry;
	turn(x, y, 0, -7, deg, &tx, &ty);
	turn(x, y, -5, 5, deg, &lx, &ly);
	turn(x, y, 5, 5, deg, &rx, &ry);
	tri(tx, ty, lx, ly, rx, ry, c);
}

// A station's positions newest first. The first pass: a line back through them. The second: where the newest is on
// the plot, and the way it goes (the course it sent, else from the position before; none: a dot)
static bool aprs_draw(const nav_aprs_pt_t *p, void *ctx)
{
	(void)ctx;
	bool newest;
	uint8_t i = pick_station(p, &newest);
	if (i == APRS_SHOWN)
		return true;
	int32_t x, y;
	project(ad.pj, p->lat, p->lon, &x, &y);
	uint16_t bit = (uint16_t)(1u << i);
	if (!newest && !ad.labels)
		seg(ad.x[i], ad.y[i], x, y, ad.c, 0);
	if (!newest && ad.labels) {
		int ex = ad.nx[i] - (int)x, ny = (int)y - ad.ny[i];	// on the screen: east, north
		if ((ad.pending & bit) && (ex > 2 || ex < -2 || ny > 2 || ny < -2)) {
			ad.deg[i] = (int16_t)(nav_bearing_d10(ex, ny) / 10);
			ad.pending &= (uint16_t)~bit;
		}
	}
	ad.x[i] = x;
	ad.y[i] = y;
	if (!newest || !ad.labels || x < clip_x0 - 4 || x > clip_x1 + 4 || y < clip_y0 - 4 || y > clip_y1 + 4)
		return true;
	ad.nx[i] = (int16_t)x;	// on the plot: fits
	ad.ny[i] = (int16_t)y;
	ad.here |= bit;
	memcpy(ad.call[i], p->call, sizeof ad.call[i]);
	ad.call[i][NAV_APRS_CALL_LEN] = '\0';
	if (p->course != NAV_COURSE_NONE) {
		ad.deg[i] = (int16_t)((((int)p->course - ad.rot) % 360 + 360) % 360);
	} else {
		ad.deg[i] = -1;
		ad.pending |= bit;
	}
	return true;
}

// A station's callsign beside it where no other name is (k: the place, 0 to 11): right, left, above, below, the four
// corners, then right, left, above and below again 10 pixels further out (a station beside the radio's marker, or in a
// crowd). On a plate of the background a pixel wider each side, so the lines under it (tracks, roads, the shore) don't
// run through it (draw_map says whose names come first)
static bool aprs_name_at(uint8_t i, int k)
{
	const font_t *f = ui_layout.tiny;
	int tw = gfx_text_width(f, ad.call[i]), cx = ad.nx[i], cy = ad.ny[i];
	int j = k < 8 ? k : k - 8, far = k < 8 ? 0 : 10;
	int lx = j < 2 ? (j ? cx - 8 - far - tw : cx + 8 + far) : j < 4 ? cx - tw / 2 : (j & 1) ? cx - 6 - tw : cx + 6;
	int ly = j < 2 ? cy - f->h / 2 : j == 2 ? cy - 9 - far - f->h : j == 3 ? cy + 9 + far : j < 6 ? cy - 6 - f->h :
		 cy + 6;
	if (!take(lx - 1, ly, tw + 2, f->h))
		return false;
	gfx_fill(lx - 1, ly, tw + 2, f->h, ui_col.bg);
	gfx_text(f, lx, ly, ad.call[i], ad.c);
	return true;
}

// Where the stations are now and their callsigns, in an order that doesn't follow who was heard last (aprs_names): the
// arrows by callsign, the first drawn last, on top; then the names, those placed on the last map first in their order,
// each where it was if that is still free, and the rest by callsign. noinline: its lists stay off the stack under the
// log's walk
static __attribute__((noinline)) void aprs_names(void)
{
	uint8_t ord[APRS_SHOWN], turn[APRS_SHOWN], n = 0;
	for (uint8_t i = 0; i < pick.n; i++) {
		if (!(ad.here & (1u << i)))
			continue;
		uint8_t at = n;
		while (at > 0 && strcmp(ad.call[ord[at - 1]], ad.call[i]) < 0) {
			ord[at] = ord[at - 1];
			at--;
		}
		ord[at] = i;
		n++;
	}
	for (uint8_t a = 0; a < n; a++) {
		uint8_t i = ord[a];
		if (ad.deg[i] >= 0)
			station_arrow(ad.nx[i], ad.ny[i], ad.deg[i], ad.c);
		else
			disc(ad.nx[i], ad.ny[i], 3, ad.c);	// no direction known: where it is
	}
	// From the callsign last to first (the arrows' order) to: placed last time, in their turn, then the callsign
	for (uint8_t a = 0; a < n; a++) {
		uint16_t h = call_hash(ad.call[ord[a]]);
		turn[a] = APRS_SHOWN;
		for (uint8_t t = 0; t < n_aprs_placed; t++) {
			if (aprs_placed[t].hash == h) {
				turn[a] = t;
				break;
			}
		}
	}
	for (uint8_t a = 1; a < n; a++) {
		uint8_t o = ord[a], t = turn[a], at = a;
		while (at > 0 && (turn[at - 1] > t || (turn[at - 1] == t && t == APRS_SHOWN &&
						     strcmp(ad.call[ord[at - 1]], ad.call[o]) > 0))) {
			ord[at] = ord[at - 1];
			turn[at] = turn[at - 1];
			at--;
		}
		ord[at] = o;
		turn[at] = t;
	}
	uint8_t was[APRS_SHOWN];
	for (uint8_t a = 0; a < n; a++)
		was[a] = turn[a] < n_aprs_placed ? aprs_placed[turn[a]].k : 0xFFu;
	n_aprs_placed = 0;
	for (uint8_t a = 0; a < n; a++) {
		uint8_t i = ord[a];
		if (panning && pan_name[0] && strcmp(ad.call[i], pan_name) == 0)
			continue;	// shown from its Heard page: its callsign is by the crosshair already
		for (int t = was[a] < 12 ? -1 : 0; t < 12; t++) {
			int k = t < 0 ? was[a] : t;
			if ((t >= 0 && t == was[a]) || !aprs_name_at(i, k))
				continue;
			aprs_placed[n_aprs_placed].hash = call_hash(ad.call[i]);
			aprs_placed[n_aprs_placed].k = (uint8_t)k;
			n_aprs_placed++;
			break;
		}
	}
}

// With nothing of them in the log (its setting off, or no clock yet to log by): the stations in APRS's own list, each
// where its last position put it, an arrow along its course or a dot, and its callsign beside it where there is room.
// noinline: its station copy leaves the stack before the waypoints' calls
static __attribute__((noinline)) void heard_list_overlay(const proj_t *pj, int rot)
{
	color_t c = aprs_color();
	const font_t *f = ui_layout.tiny;
	uint8_t n = ui_svc_aprs_station_count();
	for (uint8_t i = 0; i < n; i++) {
		aprs_station_t s;
		int32_t x, y;
		if (!ui_svc_aprs_station(i, &s) || !s.has_pos)
			continue;
		project(pj, s.lat, s.lon, &x, &y);
		if (x < clip_x0 - 4 || x > clip_x1 + 4 || y < clip_y0 - 4 || y > clip_y1 + 4)
			continue;
		if (s.course != 0xFFFFu && s.speed_kn != 0xFFFFu && s.speed_kn > 0)
			station_arrow((int)x, (int)y, (((int)s.course - rot) % 360 + 360) % 360, c);
		else
			disc((int)x, (int)y, 3, c);
		if (panning && pan_name[0] && strcmp(s.call, pan_name) == 0)
			continue;	// its callsign is by the crosshair already
		int tw = gfx_text_width(f, s.call), lx = (int)x + 8, ly = (int)y - f->h / 2;
		if (!take(lx - 1, ly, tw + 2, f->h)) {
			lx = (int)x - 8 - tw;
			if (!take(lx - 1, ly, tw + 2, f->h))
				continue;
		}
		gfx_fill(lx - 1, ly, tw + 2, f->h, ui_col.bg);
		gfx_text(f, lx, ly, s.call, c);
	}
}

// noinline: its frame leaves the stack before the waypoints' calls, the UI task's deepest
static __attribute__((noinline)) void aprs_overlay(const nav_view_t *v, const proj_t *pj, int rot, bool labels)
{
	memset(&ad, 0, sizeof ad);
	ad.pj = pj;
	ad.c = aprs_color();
	ad.rot = rot;
	ad.labels = labels;
	pick_start(v);
	(void)ui_svc_nav_aprs_each(ui_st.now_ms, aprs_back_s(v), aprs_draw, NULL);
	if (labels)
		aprs_names();
}

static bool first_point(const nav_point_t *p, void *ctx)
{
	*(nav_point_t *)ctx = *p;
	return false;
}

// The radio's marker: an arrow along the course while it moves (turned with the plot), else a dot in a ring
static void marker(int x, int y, const nav_view_t *v, int rot)
{
	if (v->fix && v->moving && v->pos.course != NAV_COURSE_NONE) {
		int tx, ty, lx, ly, rx, ry, deg = (int)v->pos.course - rot;
		turn(x, y, 0, -9, deg, &tx, &ty);
		turn(x, y, -6, 7, deg, &lx, &ly);
		turn(x, y, 6, 7, deg, &rx, &ry);
		tri(tx, ty, lx, ly, rx, ry, ui_col.fg);
	} else {
		disc(x, y, 3, v->fix ? ui_col.fg : ui_col.dim);
		circle(x, y, 6, v->fix ? ui_col.fg : ui_col.dim);
	}
}

#if CONFIG_NAV_BASEMAP
// --- The basemap (navigate/basemap.h): the region's water, roads, tracks, towns, peaks, spot heights and huts under
// the track, more of it the closer the scale ---

// The finest class a scale shows (docs/spec/navigate.md 7.3): lines and towns reach classes 1 and 2 a scale further
// out than the marks (peaks, spot heights and huts), which crowd sooner; class 3 of both from 2 km in
static uint8_t bm_class(uint32_t bar_m, bool marks)
{
	if (marks)
		return bar_m >= 50000u ? 0 : bar_m >= 10000u ? 1 : bar_m > 2000u ? 2 : 3;
	return bar_m >= 100000u ? 0 : bar_m >= 20000u ? 1 : bar_m >= 5000u ? 2 : 3;
}

// Water: its lines (the coast, the lakes' shores, the rivers) in blue, the foreground on the plain displays
static color_t bm_water(void)
{
	return plain() ? ui_col.fg : light_bg() ? RGB565(0x20, 0x60, 0xC8) : RGB565(0x40, 0x90, 0xF0);
}

// ... and the sea and the lakes filled: a dark blue on the dark themes, under the names and the track, which stay the
// brighter; a pale one on Light; on the plain displays the dim color in a sparse grid of dots
static color_t bm_water_fill(void)
{
	return plain() ? ui_col.dim : light_bg() ? RGB565(0xCC, 0xE2, 0xF8) : RGB565(0x10, 0x2C, 0x58);
}

// The ground under a point of the plot: e1 right of its center and n1 above it, tenths of a meter on the plot's axes
static void bm_ground_at(const proj_t *pj, int64_t e1, int64_t n1, int32_t *lat, int32_t *lon)
{
	int64_t e = (e1 * pj->rc + n1 * pj->rs) / 16384, n = (n1 * pj->rc - e1 * pj->rs) / 16384;	// the turn undone
	nav_move(pj->lat, pj->lon, (int32_t)e, (int32_t)n, lat, lon);
}

// The water fill (docs/spec/navigate.md 7.4): a pixel is water when its center is inside an odd number of the rings
// (the region's edge, the coast, the lakes' shores), as a ray from it to the left crosses them. Each ring's crossings
// with the rows' centers are marked in the frame buffer, which holds only the background on the plot until then: a
// mark flips the first pixel right of a crossing between the background and the fill's color (pixel 0 for one left
// of the plot), and a walk along each row then fills from a mark to the next. The rings are read in a box round the
// plot and its rows run on FILL_FAR_DM to the left: past the region's edge from any view near it, and from one far off
// they are all to the left, in pairs
#define FILL_ROWS	320		// the rows the fill does (a taller plot goes without under them)
#define FILL_FAR_DM	25000000	// 2500 km

typedef struct {
	const proj_t *pj;
	int w, y0, rows;
	color_t ink, bg, bgv;	// the fill's color, a mark meanwhile; the background, and as gfx_get_pixel reads it
	bool have;
	int32_t x, y;		// the ring's vertex before, on the screen
	uint8_t inner[FILL_ROWS / 8];	// the rows with a mark right of pixel 0
} bm_fill_t;

// A crossing in row r: the first pixel right of it (pixel 0 for one left of the plot) flips
static void fill_mark(bm_fill_t *f, int32_t x, int r)
{
	int y = f->y0 + r;
	if (x <= 0)
		x = 0;
	else
		f->inner[r >> 3] |= (uint8_t)(1u << (r & 7));
	gfx_pixel((int)x, y, gfx_get_pixel((int)x, y) == f->bgv ? f->ink : f->bg);
}

// An edge's crossings with the rows' centers: the rows from its upper end to above its lower one, so a vertex two edges
// share counts once
static void fill_edge(bm_fill_t *f, int32_t xa, int32_t ya, int32_t xb, int32_t yb)
{
	if (ya == yb || (xa >= f->w && xb >= f->w))
		return;	// along a row, or right of the plot
	if (ya > yb) {
		int32_t t = xa;
		xa = xb;
		xb = t;
		t = ya;
		ya = yb;
		yb = t;
	}
	int32_t r0 = ya - f->y0 > 0 ? ya - f->y0 : 0, r1 = yb - f->y0 < f->rows ? yb - f->y0 : f->rows;
	int64_t den = 2 * (int64_t)(yb - ya);
	for (int32_t r = r0; r < r1; r++) {
		int32_t x = 0;
		if (xa >= 0 || xb >= 0) {
			// at the row's center y + 1/2 the edge is at xa + (xb - xa)(y + 1/2 - ya)/(yb - ya); the first pixel
			// right of it, floor(that - 1/2) + 1
			int64_t num = (int64_t)(xb - xa) * (2 * (int64_t)(f->y0 + r - ya) + 1) + (2 * (int64_t)xa - 1) * (den / 2);
			int64_t q = num >= 0 ? num / den : -((-num + den - 1) / den);
			if (q + 1 >= f->w)
				continue;
			x = (int32_t)(q + 1);
		}
		fill_mark(f, x, r);
	}
}

static bool fill_vertex(uint8_t kind, bool first, int32_t lat, int32_t lon, void *ctx)
{
	(void)kind;
	bm_fill_t *f = ctx;
	int32_t x, y;
	project(f->pj, lat, lon, &x, &y);
	if (!first && f->have)
		fill_edge(f, f->x, f->y, x, y);
	f->have = true;
	f->x = x;
	f->y = y;
	return true;
}

// Water from x0 to x1 in row y: the fill's color, or on the plain displays its dots (every 4 pixels on every 3rd row,
// staggered), the marks between them back to the background
static void fill_run(const bm_fill_t *f, int x0, int x1, int y)
{
	if (!plain()) {
		gfx_fill(x0, y, x1 - x0, 1, f->ink);
		return;
	}
	for (int x = x0; x < x1; x++)
		gfx_pixel(x, y, y % 3 == 0 && (x + y / 3 * 2) % 4 == 0 ? f->ink : f->bg);
}

// The box the rings are read in: the plot's corners and its top and bottom rows' far left ends, two pixels wider all
// round; turned, a row's run across the region curves a little on the ground, so a 32nd more. Its own frame, gone
// before the rings are read
static void __attribute__((noinline)) fill_box(const proj_t *pj, int w, int y0, int y1, bm_box_t *b)
{
	int32_t k = (int32_t)pj->bar_m * 10;	// tenths of a meter in BAR_PX pixels
	b->lat0 = b->lon0 = INT32_MAX;
	b->lat1 = b->lon1 = INT32_MIN;
	for (int i = 0; i < 6; i++) {
		int c = i % 3, py = i < 3 ? y0 - 2 : y1 + 3;	// left, right, far left; top, bottom
		int32_t lat, lon;
		bm_ground_at(pj, c == 2 ? -(int64_t)FILL_FAR_DM : (int64_t)((c ? w + 2 : -2) - pj->cx) * k / BAR_PX,
			     (int64_t)(pj->cy - py) * k / BAR_PX, &lat, &lon);
		b->lat0 = lat < b->lat0 ? lat : b->lat0;
		b->lat1 = lat > b->lat1 ? lat : b->lat1;
		b->lon0 = lon < b->lon0 ? lon : b->lon0;
		b->lon1 = lon > b->lon1 ? lon : b->lon1;
	}
	if (pj->rs != 0) {
		int32_t dla = (b->lat1 - b->lat0) / 32, dlo = (b->lon1 - b->lon0) / 32;
		b->lat0 -= dla;
		b->lat1 += dla;
		b->lon0 -= dlo;
		b->lon1 += dlo;
	}
}

static void __attribute__((noinline)) bm_fill(const proj_t *pj, uint8_t cls, int w, int y0, int y1)
{
	bm_box_t b;
	fill_box(pj, w, y0, y1, &b);
	bm_fill_t f;
	memset(&f, 0, sizeof f);
	f.pj = pj;
	f.w = w;
	f.y0 = y0;
	f.rows = y1 - y0 + 1 < FILL_ROWS ? y1 - y0 + 1 : FILL_ROWS;
	f.ink = bm_water_fill();
	f.bg = ui_col.bg;
	f.bgv = gfx_get_pixel(0, y0);
	basemap_lines(&b, cls, BM_KIND(BM_COAST) | BM_KIND(BM_LAKE) | BM_KIND(BM_EDGE), fill_vertex, &f);
	// each row from the left: pixel 0 holds every crossing left of its center; a row with no other mark is one run
	for (int r = 0; r < f.rows; r++) {
		int y = y0 + r, start = 0;
		bool in = gfx_get_pixel(0, y) != f.bgv;
		if (f.inner[r >> 3] & (1u << (r & 7))) {
			for (int x = 1; x < w; x++) {
				if (gfx_get_pixel(x, y) == f.bgv)
					continue;
				in = !in;
				if (in) {
					start = x;
				} else {
					fill_run(&f, start, x, y);
					gfx_pixel(x, y, f.bg);	// the mark that ends it is out
				}
			}
		}
		if (in)
			fill_run(&f, start, w, y);
	}
}

typedef struct {
	const proj_t *pj;
	color_t water, road;
	bool plain;	// one color: every line of the basemap dashed, so the track log's is the solid one
	bool have;
	int32_t x, y;
} bm_lines_t;

// Water in its color, roads dim (other roads dashed), walking tracks in the foreground in short dashes, the way a topo
// map draws them, and bold: two pixels wide, so they stand out from the contours and the roads
static bool bm_vertex(uint8_t kind, bool first, int32_t lat, int32_t lon, void *ctx)
{
	bm_lines_t *l = ctx;
	int32_t x, y;
	project(l->pj, lat, lon, &x, &y);
	if (!first && l->have) {
		uint8_t dash = kind == BM_TRACK ? 2 : kind == BM_ROAD || l->plain ? 4 : 0;
		seg_w(l->x, l->y, x, y, kind <= BM_RIVER ? l->water : kind == BM_TRACK ? ui_col.fg : l->road, dash,
		      kind == BM_TRACK);
	}
	l->have = true;
	l->x = x;
	l->y = y;
	return true;
}

// The box the plot can show (any turn): its center and half its diagonal round it
static void bm_box(const proj_t *pj, int half_px, bm_box_t *b)
{
	int32_t r = (int32_t)((int64_t)half_px * pj->bar_m * 10 / BAR_PX);
	nav_move(pj->lat, pj->lon, -r, -r, &b->lat0, &b->lon0);
	nav_move(pj->lat, pj->lon, r, r, &b->lat1, &b->lon1);
}

static void __attribute__((noinline)) bm_lines(const proj_t *pj, const bm_box_t *box, uint8_t cls)
{
	bm_lines_t l;
	memset(&l, 0, sizeof l);
	l.pj = pj;
	l.water = bm_water();
	l.road = ui_col.dim;
	l.plain = plain();
	basemap_lines(box, cls, BM_KINDS_ALL & ~BM_KIND(BM_EDGE), bm_vertex, &l);
}

typedef struct {
	const proj_t *pj;
	bool labels;	// the second pass: names, where there is room
	bool names;	// the towns', peaks' and huts' names (the settings' Map names); a peak keeps its height without
	uint8_t kept;	// the places kept clear before any name (the scale, north, the radio, the crosshair)
	uint8_t marks;	// the finest class of peak and hut
} bm_points_t;

// A town is a ring, a peak a triangle, a hut a house; then, in a second pass after the waypoints' names, their names
// and the spot heights (a dot and its height). A symbol's name is left out with it, and so is one that would cover the
// scale, north, the radio or the crosshair. With Map names off a peak shows its height alone, as a spot height does
static bool bm_point(const bm_point_t *p, void *ctx)
{
	const bm_points_t *d = ctx;
	if (p->kind != BM_TOWN && p->cls > d->marks)
		return true;
	int32_t x32, y32;
	project(d->pj, p->lat, p->lon, &x32, &y32);
	if (x32 < clip_x0 - 4 || x32 > clip_x1 + 4 || y32 < clip_y0 - 4 || y32 > clip_y1 + 4)
		return true;
	int x = (int)x32, y = (int)y32;
	if (!untaken_n(x - 4, y - 4, 9, 9, d->kept))
		return true;	// under the scale, north, the radio or the crosshair: left out, its name too
	if (p->kind == BM_SPOT) {
		// a spot height: no symbol of its own in the first pass; in the second a dot and its height, where both fit
		// (the dot on the plot: a height without it would say nothing)
		if (!d->labels || x - 1 < clip_x0 || x > clip_x1 || y - 1 < clip_y0 || y > clip_y1)
			return true;
		char t[8];
		sbuf_t b;
		sb_init(&b, t, sizeof t);
		sb_u32(&b, p->height, 1);
		const font_t *f = ui_layout.tiny;
		int tw = gfx_text_width(f, t);
		for (int i = 0; i < 4; i++) {
			int lx = i == 0 ? x + 3 : i == 1 ? x - 3 - tw : x - tw / 2;
			int ly = i < 2 ? y - f->h / 2 : i == 2 ? y - 3 - f->h : y + 3;
			if (take(lx - 1, ly - 1, tw + 2, f->h + 2)) {
				map_plate(f, lx, ly, tw);
				gfx_text(f, lx, ly, t, ui_col.dim);
				gfx_fill(x - 1, y - 1, 2, 2, ui_col.dim);
				break;
			}
		}
		return true;
	}
	if (!d->labels) {
		if (p->kind == BM_TOWN) {
			circle(x, y, 2, ui_col.fg);
		} else if (p->kind == BM_PEAK) {
			tri(x, y - 3, x - 3, y + 2, x + 3, y + 2, ui_col.dim);
		} else {
			tri(x, y - 4, x - 4, y, x + 4, y, ui_col.fg);	// the roof
			gfx_fill(x - 2, y, 5, 3, ui_col.fg);
		}
		return true;
	}
	if (!d->names && (p->kind != BM_PEAK || p->height == 0))
		return true;
	char t[32];	// a name of up to 24 characters and a peak's height
	sbuf_t b;
	sb_init(&b, t, sizeof t);
	if (d->names)
		sb_str(&b, p->name);
	if (p->kind == BM_PEAK && p->height != 0) {
		if (d->names)
			sb_chr(&b, ' ');
		sb_u32(&b, p->height, 1);
	}
	// to the right, the left, above or below, the first place a pixel clear of any other name all round
	const font_t *f = ui_layout.tiny;
	int tw = gfx_text_width(f, t);
	for (int i = 0; i < 4; i++) {
		int lx = i == 0 ? x + 6 : i == 1 ? x - 6 - tw : x - tw / 2;
		int ly = i < 2 ? y - f->h / 2 : i == 2 ? y - 5 - f->h : y + 5;
		if (take(lx - 1, ly - 1, tw + 2, f->h + 2)) {
			map_plate(f, lx, ly, tw);
			gfx_text(f, lx, ly, t, p->kind == BM_PEAK ? ui_col.dim : ui_col.fg);
			break;
		}
	}
	return true;
}

static void __attribute__((noinline)) bm_points(const proj_t *pj, const bm_box_t *box, uint32_t bar_m, bool labels,
						 bool names, uint8_t kept)
{
	bm_points_t d = { pj, labels, names, kept, bm_class(bar_m, true) };
	basemap_points(box, bm_class(bar_m, false), bm_point, &d);
}
#endif

#define MAP_MIN_PLOT	48	// the plot's least height under a two-line header (half that under one line)

// The header's two lines: the point gone to (its name and distance) or the track, then its bearing and the speed;
// while panning, how far and which way the crosshair is from the radio ("--" without a fix), after the name of a place
// another screen showed there, then its coordinates
static void header_text(const nav_view_t *v, char *a, size_t na, char *c, size_t nc)
{
	sbuf_t b;
	sb_init(&b, a, na);
	if (panning) {
		if (pan_name[0]) {	// a place another screen showed: what it is first, dropped before the distance is cut
			sb_str(&b, TEXT_ALT_OPEN);
			sb_str(&b, pan_name);
			sb_str(&b, "  " TEXT_ALT_NEXT TEXT_ALT_CLOSE);
		}
		if (v->fix) {
			sb_dist(&b, nav_distance_m(v->pos.lat, v->pos.lon, pan_lat, pan_lon));
			sb_chr(&b, ' ');
			sb_deg(&b, v, nav_bearing(v->pos.lat, v->pos.lon, pan_lat, pan_lon));
		} else {
			sb_str(&b, "--");
		}
		sb_init(&b, c, nc);
		sb_coord(&b, pan_lat, 'N', 'S');
		sb_chr(&b, ' ');
		sb_coord(&b, pan_lon, 'E', 'W');
		return;
	}
	bool target = v->target.kind != NAV_TARGET_NONE;
	if (target) {
		sb_target(&b, v);
		if (v->fix) {
			sb_str(&b, "  ");
			sb_dist(&b, nav_distance_m(v->pos.lat, v->pos.lon, v->target.lat, v->target.lon));
		}
	} else {
		if (v->log_on && !v->gps_lock) {	// Record tracks on, the GPS lock not yet one it trusts
			sb_str(&b, TR(NAV_BODY_TRACK_WAIT, "Waiting for GPS lock"));
		} else {
			sb_str(&b, v->log_on ? TR(NAV_BODY_TRACK, "Track ") : TR(NAV_BODY_TRACK_OFF, "Track off "));
			sb_u32(&b, v->points, 1);
			sb_str(&b, TR(NAV_VALUE_POINTS, " points"));
		}
	}
	sb_init(&b, c, nc);
	if (!v->fix) {
		sb_str(&b, TR(NAV_WHY_NO_FIX, "No GPS fix yet"));
	} else {
		if (target) {
			sb_deg(&b, v, nav_bearing(v->pos.lat, v->pos.lon, v->target.lat, v->target.lon));
			sb_str(&b, "  ");
		}
		if (v->pos.speed_kmh != NAV_SPEED_NONE)
			sb_kmh(&b, v->pos.speed_kmh);
	}
}

// The header: two lines, or one where two would leave the plot too small (the target, else the speed or why there's
// none), none on the smallest displays. Returns where the plot starts
static int __attribute__((noinline)) map_header(const nav_view_t *v, int y, int bottom)
{
	const font_t *f = ui_layout.small;
	char a[40], c[40], fit[40];
	header_text(v, a, sizeof a, c, sizeof c);
	bool first = panning || v->target.kind != NAV_TARGET_NONE;
	color_t ca = first ? ui_col.fg : ui_col.dim, cc = v->fix || panning ? ui_col.fg : ui_col.warn;
	int w = gfx_width();
	if (bottom - (y + 2 * f->h + 2) >= MAP_MIN_PLOT) {
		gfx_text_fit(f, a, w, fit, sizeof fit);
		gfx_text(f, 0, y, fit, ca);
		gfx_text_fit(f, c, w, fit, sizeof fit);
		gfx_text(f, 0, y + f->h, fit, cc);
		y += 2 * f->h + 2;
	} else if (bottom - (y + f->h + 2) >= MAP_MIN_PLOT / 2) {
		gfx_text_fit(f, first ? a : c, w, fit, sizeof fit);
		gfx_text(f, 0, y, fit, first ? ca : cc);
		y += f->h + 2;
	} else {
		return y;
	}
	gfx_hline(0, y - 1, w, ui_col.line);
	return y;
}

// The zoom the map draws at: Auto picks the closest scale that has the point gone to within half pixels of the center
// (bar pixels being the scale bar's meters), the default without one
static uint8_t map_zoom(const nav_view_t *v, int half, int bar)
{
	if (v->zoom < NAV_ZOOM_COUNT)
		return v->zoom;
	if (v->target.kind == NAV_TARGET_NONE || !v->fix || half < 4)
		return NAV_ZOOM_DEFAULT;
	uint64_t need = (uint64_t)nav_distance_m(v->pos.lat, v->pos.lon, v->target.lat, v->target.lon) * (uint32_t)bar /
			(uint32_t)half;
	for (uint8_t z = 0; z < NAV_ZOOM_COUNT; z++) {
		if (zoom_m[z] >= need)
			return z;
	}
	return NAV_ZOOM_COUNT - 1;
}

// The plot's center: the crosshair while panning, the radio, else where the track ends, else the target
static bool map_center(const nav_view_t *v, int32_t *lat, int32_t *lon)
{
	nav_point_t last;
	if (panning) {
		*lat = pan_lat;
		*lon = pan_lon;
	} else if (v->fix) {
		*lat = v->pos.lat;
		*lon = v->pos.lon;
	} else if (ui_svc_nav_track_each(1, first_point, &last) == 1) {
		*lat = last.lat;
		*lon = last.lon;
	} else if (v->target.kind != NAV_TARGET_NONE) {
		*lat = v->target.lat;
		*lon = v->target.lon;
	} else {
		return false;
	}
	return true;
}

#if CONFIG_NAV_TOPO
// --- Contour lines from the height grids in the data flash (docs/spec/navigate.md 9.4) ---

// The tile being drawn. Only the UI task draws, so there is one, and not on its stack. Places on the grid are in
// units of a 256th of a fine square, east and south of the plot's center; a unit east or south is so many pixels
// right and down (x 2^20): the grid's turn against the plot's north, the plot's turn (Track up) and its scale are all
// in those four numbers
static struct {
	int32_t xe, xs, ye, ys;
	int32_t ue0, us0;	// the grid's first base sample from the center, units
	int32_t ue, us;		// the tile's first sample (its north-west corner)
	int32_t pitch;		// from a sample to the next: 256 on the fine grid, 256 * TOPO_RATIO on the base one
	int16_t cx, cy;		// the plot's center on the screen
	uint16_t every;		// a line every so many half steps of height
	uint16_t skip;		// the base tile: the fine tiles drawn in its place (the file's mask)
	bool base;
	uint8_t dash;		// the lines' dashes on a plain display (0: solid); every fifth is solid there too
	color_t c, cb;		// the lines, and every fifth
} td;
#define TOPO_UNITS	256			// ... in a fine square
#define TOPO_SCALE_MAX	5000u			// no lines zoomed out past this scale

// The lines' browns: dark under the map on the dark themes, pale on Light, every fifth line the stronger
static color_t topo_color(bool fifth)
{
	if (plain())
		return ui_col.dim;
	if (light_bg())
		return fifth ? RGB565(0xA8, 0x70, 0x30) : RGB565(0xD8, 0xB8, 0x90);
	return fifth ? RGB565(0xB0, 0x76, 0x34) : RGB565(0x70, 0x48, 0x1E);
}

// A place on the grid, on the screen
static void topo_px(int32_t ue, int32_t us, int32_t *x, int32_t *y)
{
	*x = td.cx + (int32_t)(((int64_t)td.xe * ue + (int64_t)td.xs * us) >> 20);
	*y = td.cy + (int32_t)(((int64_t)td.ye * ue + (int64_t)td.ys * us) >> 20);
}

// A square of the grid (its north-west corner and its side) reaches the plot
static bool topo_seen(int32_t ue, int32_t us, int32_t side)
{
	int32_t x, y, x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
	for (int i = 0; i < 4; i++) {
		topo_px(ue + (i & 1 ? side : 0), us + (i & 2 ? side : 0), &x, &y);
		x0 = x < x0 ? x : x0;
		x1 = x > x1 ? x : x1;
		y0 = y < y0 ? y : y0;
		y1 = y > y1 ? y : y1;
	}
	return x1 >= clip_x0 && x0 <= clip_x1 && y1 >= clip_y0 && y0 <= clip_y1;
}

// A tile's row and the row north of it: the squares between them, and through each the lines whose height lies
// between its corners' (marching squares). A sample of s steps stands for the middle of its step, 2 s + 1 half
// steps, and the lines are at even counts, so no corner is ever on a line
static bool topo_row(void *ctx, int y, const uint16_t *up, const uint16_t *row)
{
	// a line's two sides for each set of corners above it (8 north-west, 4 north-east, 2 south-east, 1 south-west):
	// a side in each half, 0 north, 1 east, 2 south, 3 west; 0xFF none (the two saddles are told apart below)
	static const uint8_t sides[16] = { 0xFF, 0x32, 0x21, 0x31, 0x01, 0xFF, 0x02, 0x03, 0x03, 0x02, 0xFF, 0x01, 0x31, 0x21,
					   0x32, 0xFF };
	(void)ctx;
	if (up == NULL)
		return true;
	const int squares = td.base ? TOPO_BASE : TOPO_FINE, every = td.every;
	const int32_t us = td.us + (y - 1) * td.pitch;
	for (int x = 0; x < squares; x++) {
		int a = 2 * up[x] + 1, b = 2 * up[x + 1] + 1, c = 2 * row[x] + 1, e = 2 * row[x + 1] + 1;
		int lo = a < b ? a : b, hi = a > b ? a : b;
		lo = c < lo ? c : lo;
		lo = e < lo ? e : lo;
		hi = c > hi ? c : hi;
		hi = e > hi ? e : hi;
		int level = (lo / every + 1) * every;
		// no line here, or a base square a fine tile draws
		if (level >= hi || (td.base && ((td.skip >> ((y - 1) / (TOPO_BASE / TOPO_SUB) * TOPO_SUB +
								     x / (TOPO_BASE / TOPO_SUB))) & 1u) != 0))
			continue;
		const int32_t ue = td.ue + x * td.pitch;
		for (; level < hi; level += every) {
			int set = (a > level ? 8 : 0) | (b > level ? 4 : 0) | (e > level ? 2 : 0) | (c > level ? 1 : 0);
			uint8_t pair[2] = { sides[set], 0xFF };
			if (set == 5 || set == 10) {
				// a saddle: its middle says which two corners the lines part
				bool mid = a + b + c + e > 4 * level;
				pair[0] = (set == 5) == mid ? 0x03 : 0x01;
				pair[1] = (set == 5) == mid ? 0x21 : 0x32;
			}
			bool fifth = level % (5 * every) == 0;
			for (int k = 0; k < 2 && pair[k] != 0xFF; k++) {
				int32_t px[2], py[2];
				for (int end = 0; end < 2; end++) {
					// where the line meets that side: between its two samples, by their heights
					int side = (pair[k] >> (4 * end)) & 3;
					int va = side == 2 ? c : side == 1 ? b : a, vb = side == 0 ? b : side == 3 ? c : e;
					int32_t along = td.pitch * (level - va) / (vb - va);
					topo_px(ue + (side == 1 ? td.pitch : (side & 1) == 0 ? along : 0),
						us + (side == 2 ? td.pitch : (side & 1) != 0 ? along : 0), &px[end], &py[end]);
				}
				seg(px[0], py[0], px[1], py[1], fifth ? td.cb : td.c, fifth ? 0 : td.dash);
			}
		}
	}
	return true;
}

// The plot as the grid sees it: where the grid's first base sample is from the plot's center, and what a step
// east and a step south on the grid are on the screen. False where the grid has no place for the center
static bool __attribute__((noinline)) topo_view(const proj_t *pj, const topo_info_t *ti)
{
	int64_t e0, n0, e1, n1, e2, n2;
	int32_t la, lo, pe1, pn1, pe2, pn2;
	if (!nav_nztm_mm(pj->lat, pj->lon, &e0, &n0))
		return false;
	// A kilometer north and a kilometer east of the center, on the plot (tenths of a meter) and on the grid
	// (millimeters): between them the grid's turn and scale against the plot's
	nav_move(pj->lat, pj->lon, 0, 10000, &la, &lo);
	nav_offset_dm(pj->lat, pj->lon, la, lo, &pe1, &pn1);
	if (!nav_nztm_mm(la, lo, &e1, &n1))
		return false;
	nav_move(pj->lat, pj->lon, 10000, 0, &la, &lo);
	nav_offset_dm(pj->lat, pj->lon, la, lo, &pe2, &pn2);
	if (!nav_nztm_mm(la, lo, &e2, &n2))
		return false;
	e1 -= e0;
	n1 -= n0;
	e2 -= e0;
	n2 -= n0;
	const int64_t det = e1 * n2 - e2 * n1;
	if (det == 0)
		return false;
	// The plot's east and north (x det) for a millimeter east on the grid, and for one north
	const int64_t ee = pe1 * n2 - pe2 * n1, ne = pn1 * n2 - pn2 * n1, en = pe2 * e1 - pe1 * e2, nn = pn2 * e1 - pn1 * e2;
	// ... turned as the plot is and in pixels (BAR_PX to the bar's meters) a unit, x 2^20: the turn is x 16384, so
	// 64 remains; a unit is so many micrometers (125,000 on a 160 m base grid), a tenth of a meter 100,000
	const int32_t unit_um = (int32_t)((int64_t)ti->cell_m * 1000000 / (TOPO_RATIO * TOPO_UNITS));
	const int64_t scale = (int64_t)BAR_PX * 64, per = (int64_t)pj->bar_m * 10000;
	td.xe = (int32_t)((ee * pj->rc - ne * pj->rs) * scale / det * unit_um / per);
	td.ye = (int32_t)(-(ee * pj->rs + ne * pj->rc) * scale / det * unit_um / per);
	td.xs = (int32_t)(-(en * pj->rc - nn * pj->rs) * scale / det * unit_um / per);
	td.ys = (int32_t)((en * pj->rs + nn * pj->rc) * scale / det * unit_um / per);
	td.cx = (int16_t)pj->cx;
	td.cy = (int16_t)pj->cy;
	td.ue0 = (int32_t)(((int64_t)ti->west_m * 1000 - e0) * 1000 / unit_um);
	td.us0 = (int32_t)((n0 - (int64_t)ti->north_m * 1000) * 1000 / unit_um);
	return true;
}

// The lines under the map: every block the plot reaches, its fine tiles where it has them and the scale shows them,
// its base tile for the rest. Nothing (false) without a file, off the file's grid, or zoomed out past TOPO_SCALE_MAX
static bool __attribute__((noinline)) topo_lines(const proj_t *pj, uint32_t bar_m)
{
	topo_info_t ti;
	bool any = false;
	if (bar_m > TOPO_SCALE_MAX || !topo_open(&ti) || ti.grid != TOPO_GRID_NZTM2000 || !topo_view(pj, &ti))
		return false;
	// A line every 20 m to the 500 m scale, every 50 m at 1 km, every 100 m at 2 km (or the nearest whole steps)
	uint32_t gap_m = bar_m <= 500u ? 20u : bar_m <= 1000u ? 50u : bar_m <= 2000u ? 100u : 200u, gap = (gap_m + ti.step_m / 2u) / ti.step_m;
	td.every = (uint16_t)(2u * (gap != 0 ? gap : 1u));
	td.c = topo_color(false);
	td.cb = topo_color(true);
	td.dash = plain() ? 1 : 0;
	const bool fine = bar_m <= 1000u;	// zoomed out further a fine square is a pixel: the base grid's lines do
	// The blocks the plot may reach: within half its diagonal of its center (and a fiftieth, for the grid's own
	// scale), then each by its corners on the screen
	const int32_t block = TOPO_UNITS * TOPO_RATIO * TOPO_BASE, tile = block / TOPO_SUB;
	const int32_t w = clip_x1 - clip_x0 + 1, h = clip_y1 - clip_y0 + 1;
	const int32_t reach = (int32_t)((int64_t)nav_isqrt64((uint64_t)((int64_t)w * w + (int64_t)h * h)) * pj->bar_m * 51 /
					(BAR_PX * 100) * (TOPO_UNITS * TOPO_RATIO) / ti.cell_m) + 1;	// units
	const int32_t east = -td.ue0, south = -td.us0;	// the center from the grid's first sample, units east and south
	if (east + reach < 0 || south + reach < 0)
		return false;	// west or north of the grid
	const int32_t bx0 = east > reach ? (east - reach) / block : 0, by0 = south > reach ? (south - reach) / block : 0;
	int32_t bx1 = (east + reach) / block, by1 = (south + reach) / block;
	bx1 = bx1 >= ti.blocks_x ? ti.blocks_x - 1 : bx1;
	by1 = by1 >= ti.blocks_y ? ti.blocks_y - 1 : by1;
	for (int32_t by = by0; by <= by1; by++) {
		for (int32_t bx = bx0; bx <= bx1; bx++) {
			const int32_t ue = td.ue0 + bx * block, us = td.us0 + by * block;
			uint16_t mask;
			bool base;
			if (!topo_seen(ue, us, block) || !topo_block((uint16_t)bx, (uint16_t)by, &mask, &base))
				continue;
			any = true;
			if (!fine)
				mask = 0;
			if (base && mask != (1u << (TOPO_SUB * TOPO_SUB)) - 1u) {
				td.base = true;
				td.skip = mask;
				td.pitch = TOPO_UNITS * TOPO_RATIO;
				td.ue = ue;
				td.us = us;
				(void)topo_tile(-1, topo_row, NULL);
			}
			td.base = false;
			td.pitch = TOPO_UNITS;
			for (int k = 0; k < TOPO_SUB * TOPO_SUB; k++) {
				td.ue = ue + k % TOPO_SUB * tile;
				td.us = us + k / TOPO_SUB * tile;
				if (((mask >> k) & 1u) != 0 && topo_seen(td.ue, td.us, tile))
					(void)topo_tile(k, topo_row, NULL);
			}
		}
	}
	return any;
}
#endif

static void draw_map(const nav_view_t *v, int y)
{
	int w = gfx_width(), bottom = ui_layout.hint_y - 1;
	y = map_header(v, y, bottom);
	if (bottom - y < 20)
		return;
	proj_t pj = { 0, 0, w / 2, y + (bottom - y) / 2, 0, 16384, 0 };
	if (!map_center(v, &pj.lat, &pj.lon)) {
		const char *why = TR(NAV_EMPTY_MAP, "Nothing to show yet");
		const font_t *f = gfx_text_width(ui_layout.small, why) <= w ? ui_layout.small : ui_layout.tiny;
		gfx_text(f, 0, y + 2, why, ui_col.dim);
		return;
	}
	// Track up: turned so the way the radio goes (or last went) is up; north up while panning
	int rot = v->set.track_up && !panning && heading_last >= 0 ? heading_last : 0;
	pj.rc = nav_cos_q14(rot);
	pj.rs = nav_sin_q14(rot);
	clip_x0 = 0;
	clip_y0 = y;
	clip_x1 = w - 1;
	clip_y1 = bottom;
	gfx_clip(0, y, w, bottom - y + 1);
	// The scale: Auto's or the one set; the bar is shorter on narrow displays, the meters the same
	const font_t *f = ui_layout.tiny;
	int bar = BAR_PX < w / 2 ? BAR_PX : w / 2;
	zoom_shown = map_zoom(v, (w < bottom - y ? w : bottom - y) * 3 / 8, bar);
	uint32_t bar_m = zoom_m[zoom_shown];
	pj.bar_m = bar == BAR_PX ? bar_m : bar_m * BAR_PX / (uint32_t)bar;
	char scale[20];
	sbuf_t b;
	sb_init(&b, scale, sizeof scale);
	if (v->zoom == NAV_ZOOM_AUTO) {
		sb_str(&b, TR(VALUE_AUTO, "Auto"));
		sb_chr(&b, ' ');
	}
	sb_dist(&b, bar_m);
	int sy = bottom - 3, sx = 3, sw = gfx_text_width(f, scale);
	if (sx + bar + 4 + sw > w) {
		// Auto doesn't fit beside the bar: the meters alone
		sb_init(&b, scale, sizeof scale);
		sb_dist(&b, bar_m);
		sw = gfx_text_width(f, scale);
	}
	// North and the scale bar's places first: the waypoints' names keep off them
	int nx = w - 9, ny = y + 3, nh = bottom - y >= 60 ? 12 : 8;
	n_taken = 0;
	(void)take(nx - 7, ny - 1, 15, nh + 3 + f->h);
	(void)take(sx, sy - f->h, bar + 4 + sw, f->h + 3);
	name_plates = false;
#if CONFIG_NAV_BASEMAP
	// The basemap under the rest: the water filled, then its lines, the roads and the tracks
	bm_box_t bmb;
	bm_box(&pj, (w + bottom - y) * 3 / 4, &bmb);
	bm_fill(&pj, bm_class(bar_m, false), w, y, bottom);
#endif
#if CONFIG_NAV_TOPO
	// The ground's shape over the water and under everything else
	name_plates = !v->set.topo_hidden && !topo_waiting && topo_lines(&pj, bar_m);
#endif
#if CONFIG_NAV_BASEMAP
	bm_lines(&pj, &bmb, bm_class(bar_m, false));
#endif
	// The track, newest first
	trk_draw_t t;
	memset(&t, 0, sizeof t);
	t.pj = &pj;
	t.c = track_color();
	(void)ui_svc_nav_track_each(MAP_POINTS, trk_draw, &t);
	// where the radio is on the plot: the center, or off it while panning
	int32_t rx = pj.cx, ry = pj.cy;
	if (panning && v->fix)
		project(&pj, v->pos.lat, v->pos.lon, &rx, &ry);
	if (v->fix && t.newest_ok && nav_distance_m(v->pos.lat, v->pos.lon, t.newest.lat, t.newest.lon) <= JOIN_M) {
		int32_t x, y2;
		project(&pj, t.newest.lat, t.newest.lon, &x, &y2);
		seg(rx, ry, x, y2, t.c, 0);
	}
	// A course's points joined, the dashed line to the point gone to, then the waypoints over everything
	if (v->target.kind == NAV_TARGET_COURSE) {
		route_draw_t r;
		memset(&r, 0, sizeof r);
		r.pj = &pj;
		(void)ui_svc_nav_route_each(route_draw, &r);
	}
	if (v->target.kind != NAV_TARGET_NONE && v->fix) {
		int32_t x, y2;
		project(&pj, v->target.lat, v->target.lon, &x, &y2);
		seg(rx, ry, x, y2, ui_col.dim, 4);
		if (v->target.kind == NAV_TARGET_POINT || v->target.kind == NAV_TARGET_TRACBACK)
			circle((int)x, (int)y2, 5, wpt_color());
	}
	// the radio's marker and the crosshair: the names keep off them too
	if (v->fix)
		keep_clear((int)rx - 10, (int)ry - 10, 21, 21);
	if (panning)
		keep_clear(pj.cx - 8, pj.cy - 8, 17, 17);
	// a place another screen showed: its name beside the crosshair where there is room (right, left, above, below; the
	// header names it too), kept before any other name is placed
	const font_t *pnf = ui_layout.tiny;
	int pnw = panning && pan_name[0] ? gfx_text_width(pnf, pan_name) : 0, pnx = 0, pny = 0;
	for (int k = 0; pnw && k <= 4; k++) {
		if (k == 4) {
			pnw = 0;	// no room on this screen
			break;
		}
		pnx = k == 0 ? pj.cx + 10 : k == 1 ? pj.cx - 10 - pnw : pj.cx - pnw / 2;
		pny = k < 2 ? pj.cy - pnf->h / 2 : k == 2 ? pj.cy - 10 - pnf->h : pj.cy + 10;
		if (take(pnx - 1, pny, pnw + 2, pnf->h))
			break;
	}
#if CONFIG_NAV_BASEMAP
	uint8_t kept = n_taken;
	bm_points(&pj, &bmb, bar_m, false, true, kept);	// the basemap's places under the waypoints, their names after
#endif
	bool heard = v->set.aprs && heard_map();	// the stations heard: on the heard map only
	if (heard)
		aprs_overlay(v, &pj, rot, false);	// other stations' tracks under the waypoints
	wpt_draw_t wd = { &pj, &v->target, wpt_color(), false };
	(void)ui_svc_nav_wpt_each(wpt_draw, &wd);
	// Where the stations are now, over the waypoints, and their callsigns. Up close there is room for every name: the
	// waypoints' go first. From 2 km out the waypoints crowd round the radio, and the callsigns go first, so each
	// station keeps its own and the waypoints' names give way
	bool aprs_first = bar_m > 1000u;
	if (heard && aprs_first)
		aprs_overlay(v, &pj, rot, true);
	wd.labels = true;
	(void)ui_svc_nav_wpt_each(wpt_draw, &wd);
	if (heard && !aprs_first)
		aprs_overlay(v, &pj, rot, true);
	if (heard_map() && (!heard || pick.n == 0))
		heard_list_overlay(&pj, rot);	// nothing of them logged: those in APRS's own list
#if CONFIG_NAV_BASEMAP
	bm_points(&pj, &bmb, bar_m, true, !v->set.names_hidden, kept);
#endif
	if (v->fix)
		marker((int)rx, (int)ry, v, rot);
	if (panning) {
		gfx_hline(pj.cx - 7, pj.cy, 15, ui_col.fg);
		gfx_vline(pj.cx, pj.cy - 7, 15, ui_col.fg);
	}
	if (pnw) {
		gfx_fill(pnx - 1, pny, pnw + 2, pnf->h, ui_col.bg);
		gfx_text(pnf, pnx, pny, pan_name, aprs_color());
	}
	// north: a needle pointing to it (turned with the plot), N under it. The letters on the background: a line under
	// them (a track, a road) would cut them
	arrow(nx, ny + nh / 2, nh / 2, 360 - rot, ui_col.dim);
	int nw = gfx_text_width(f, "N");
	gfx_fill(nx - nw / 2 - 1, ny + nh + 1, nw + 2, f->h + 1, ui_col.bg);
	gfx_text(f, nx - nw / 2, ny + nh + 2, "N", ui_col.dim);
	gfx_hline(sx, sy, bar, ui_col.fg);
	gfx_vline(sx, sy - 3, 4, ui_col.fg);
	gfx_vline(sx + bar - 1, sy - 3, 4, ui_col.fg);
	gfx_fill(sx + bar + 3, sy - f->h + 1, sw + 2, f->h + 1, ui_col.bg);
	gfx_text(f, sx + bar + 4, sy - f->h + 2, scale, ui_col.fg);
	gfx_clip_off();
}

// The largest of the fonts that fits text in w (the smallest when none does)
static const font_t *font_for(const char *text, int w, const font_t *big, const font_t *small)
{
	return gfx_text_width(big, text) <= w ? big : small;
}

// A label over a value, the value as large as fits
static void cell(int x, int y, int w, const char *label, const char *value)
{
	const font_t *s = ui_layout.small, *m = ui_layout.medium;
	char fit[32];
	const font_t *lf = font_for(label, w - 2, s, ui_layout.tiny);
	gfx_text_fit(lf, label, w - 2, fit, sizeof fit);
	gfx_text(lf, x, y + s->h - lf->h, fit, ui_col.dim);
	const font_t *vf = font_for(value, w - 2, m, s);
	gfx_text_fit(vf, value, w - 2, fit, sizeof fit);
	gfx_text(vf, x, y + s->h, fit, ui_col.fg);
}

static int cell_h(void)
{
	return ui_layout.small->h + ui_layout.medium->h + 4;
}

// A label and its value on one line, the value at the right
static void row(int y, int w, const char *label, const char *value)
{
	const font_t *s = ui_layout.small;
	char fit[32];
	int vw = gfx_text_width(s, value);
	const font_t *lf = font_for(label, w - vw - 4, s, ui_layout.tiny);
	gfx_text_fit(lf, label, w - vw - 4, fit, sizeof fit);
	gfx_text(lf, 0, y + s->h - lf->h, fit, ui_col.dim);
	gfx_text(s, w - vw, y, value, ui_col.fg);
}

// A page's fields: field i's value into val, its label returned
typedef const char *(*field_fn)(const nav_view_t *v, const void *ctx, int i, char *val, size_t n);

// Roomy: two fields a row, label over value, in order, from y. Returns false when they don't fit above bottom
static bool fields_cells(const nav_view_t *v, const void *ctx, field_fn fn, int count, int y, int bottom)
{
	int half = gfx_width() / 2;
	if ((bottom - y) / cell_h() < (count + 1) / 2)
		return false;
	char val[24];
	for (int i = 0; i < count; i++) {
		const char *label = fn(v, ctx, i, val, sizeof val);
		cell((i % 2) * half, y + (i / 2) * cell_h(), half, label, val);
	}
	return true;
}

// Smaller: a field a line, in the order given (the ones a walk needs most first), as many as fit
static void fields_rows(const nav_view_t *v, const void *ctx, field_fn fn, const uint8_t *order, int count, int y,
			int bottom)
{
	int w = gfx_width(), pitch = ui_layout.small->h + (bottom - y >= count * (ui_layout.small->h + 1) ? 1 : 0);
	char val[24];
	for (int i = 0; i < count && y + ui_layout.small->h <= bottom; i++) {
		const char *label = fn(v, ctx, order[i], val, sizeof val);
		row(y, w, label, val);
		y += pitch;
	}
}

// --- Pointer ---

// What the pointer page shows
typedef struct {
	bool target, moving, arrived;
	bool ends;		// a course or TracBack: the way and the time to its end too
	uint32_t dist, end;	// to the point gone to; to the end (NAV_REST_UNKNOWN: not known yet)
	uint16_t brg;
} ptr_t;

static void pointer_values(const nav_view_t *v, ptr_t *p)
{
	memset(p, 0, sizeof *p);
	p->target = v->target.kind != NAV_TARGET_NONE;
	p->ends = v->target.kind == NAV_TARGET_COURSE || v->target.kind == NAV_TARGET_TRACBACK;
	p->moving = v->fix && v->moving && v->pos.course != NAV_COURSE_NONE;
	p->end = NAV_REST_UNKNOWN;
	if (p->target && v->fix) {
		p->dist = nav_distance_m(v->pos.lat, v->pos.lon, v->target.lat, v->target.lon);
		p->brg = nav_bearing(v->pos.lat, v->pos.lon, v->target.lat, v->target.lon);
		p->arrived = p->dist < ARRIVE_M;
		if (v->target.rest_m != NAV_REST_UNKNOWN)
			p->end = p->dist + v->target.rest_m;
	}
}

enum { PF_DIST, PF_BRG, PF_SPEED, PF_TTG, PF_END, PF_END_TIME, PF_COUNT };

static const char *pointer_field(const nav_view_t *v, const void *ctx, int i, char *val, size_t n)
{
	const ptr_t *p = ctx;
	sbuf_t b;
	sb_init(&b, val, n);
	bool known = p->target && v->fix;
	bool speed = v->fix && v->pos.speed_kmh != NAV_SPEED_NONE;
	switch (i) {
	case PF_DIST:
		if (known)
			sb_dist(&b, p->dist);
		else
			sb_str(&b, "--");
		return TR(NAV_LABEL_DISTANCE, "Distance");
	case PF_BRG:
		if (known)
			sb_deg(&b, v, p->brg);
		else
			sb_str(&b, "--");
		return TR(NAV_LABEL_BEARING, "Bearing");
	case PF_SPEED:
		if (speed)
			sb_kmh(&b, v->pos.speed_kmh);
		else
			sb_str(&b, "--");
		return TR(NAV_LABEL_SPEED, "Speed");
	case PF_TTG: {
		if (!p->target) {
			if (p->moving)
				sb_deg(&b, v, v->pos.course);
			else
				sb_str(&b, "--");
			return TR(NAV_LABEL_HEADING, "Heading");
		}
		// at the speed made good toward the target (the speed times the cosine of the angle off it)
		int32_t vmg10 = 0;
		if (p->moving && speed)
			vmg10 = (int32_t)v->pos.speed_kmh * 10 * nav_cos_q14((int)p->brg - (int)v->pos.course) / 16384;
		if (known && !p->arrived && vmg10 >= VMG_MIN_KMH10)
			sb_hms(&b, (uint32_t)((uint64_t)p->dist * 36u / (uint32_t)vmg10));
		else
			sb_str(&b, "--");
		return TR(NAV_LABEL_TIME_TO_GO, "Time to go");
	}
	case PF_END:
		if (p->end != NAV_REST_UNKNOWN)
			sb_dist(&b, p->end);
		else
			sb_str(&b, "--");
		return TR(NAV_LABEL_TO_END, "To the end");
	default:
		// at the speed over the ground: the way to the end bends, so not the speed made good
		if (p->end != NAV_REST_UNKNOWN && p->moving && speed && v->pos.speed_kmh > 0)
			sb_hms(&b, (uint32_t)((uint64_t)p->end * 36u / ((uint32_t)v->pos.speed_kmh * 10u)));
		else
			sb_str(&b, "--");
		return TR(NAV_LABEL_TIME_TO_END, "Time to end");
	}
}

// A hint under the ring's center, centered in w: on two lines (at a space) when one is too long
static void ring_hint(const char *text, int cx, int y, int w)
{
	const font_t *f = font_for(text, w, ui_layout.small, ui_layout.tiny);
	char a[48], c[48];
	if (gfx_text_width(f, text) > w) {
		// the last space where the first line still fits
		str_copy(a, sizeof a, text);
		int cut = -1;
		for (int i = 0; a[i] != '\0'; i++) {
			if (a[i] != ' ')
				continue;
			a[i] = '\0';
			if (gfx_text_width(f, a) <= w)
				cut = i;
			a[i] = ' ';
		}
		if (cut > 0) {
			a[cut] = '\0';
			gfx_text_fit(f, &a[cut + 1], w, c, sizeof c);
			gfx_text(f, cx - gfx_text_width(f, a) / 2, y, a, ui_col.dim);
			gfx_text(f, cx - gfx_text_width(f, c) / 2, y + f->h, c, ui_col.dim);
			return;
		}
	}
	gfx_text_fit(f, text, w, c, sizeof c);
	gfx_text(f, cx - gfx_text_width(f, c) / 2, y, c, ui_col.dim);
}

// The ring and what is in it: the arrow to the target as seen from the way the radio goes (it has no compass), or
// "Arrived", the bearing in degrees standing still, "No fix"; north on the ring and a hint where there is room
static void pointer_ring(const nav_view_t *v, const ptr_t *p, int cx, int cy, int r)
{
	const font_t *s = ui_layout.small, *m = ui_layout.medium, *l = ui_layout.large, *t = ui_layout.tiny;
	bool roomy = r >= 40;
	circle(cx, cy, r, ui_col.line);
	if (roomy)
		circle(cx, cy, r - 1, ui_col.line);
	if (p->moving && roomy) {
		int nx, ny;
		turn(cx, cy, 0, -(r - s->h / 2 - 4), 360 - v->pos.course, &nx, &ny);
		gfx_text(s, nx - gfx_text_width(s, "N") / 2, ny - s->h / 2, "N", ui_col.dim);
	}
	const char *center = NULL;
	color_t cc = ui_col.fg;
	char deg[12];
	if (!v->fix) {
		center = TR(NAV_WHY_NO_FIX_SHORT, "No fix");
		cc = ui_col.warn;
	} else if (p->arrived) {
		center = TR(NAV_STATE_ARRIVED, "Arrived");
		cc = ui_col.rx;
	} else if (p->moving) {
		// to the target, or straight ahead (the way the radio goes) without one
		int ar = roomy ? r - s->h - 6 : r - 3;	// inside the ring and its N
		arrow(cx, cy, ar, p->target ? (int)p->brg - (int)v->pos.course : 0, p->target ? wpt_color() : ui_col.dim);
	} else if (p->target) {
		sbuf_t b;
		sb_init(&b, deg, sizeof deg);
		sb_u32(&b, north_deg(v, p->brg), 1);
		sb_chr(&b, '\xb0');
		if (v->set.magnetic)
			sb_chr(&b, 'M');
		center = deg;
	}
	if (center != NULL) {
		int room = 2 * r - 6;
		const font_t *cf = font_for(center, room, l, font_for(center, room, m, font_for(center, room, s, t)));
		int x = cx - gfx_text_width(cf, center) / 2, x_max = gfx_width() - gfx_text_width(cf, center);
		gfx_text(cf, x < x_max ? x : x_max, cy - cf->h / 2, center, cc);
	}
	if (roomy && v->fix && !p->moving && !p->arrived)
		ring_hint(TR(NAV_BODY_MOVE_FOR_ARROW, "Walk for the arrow"), cx, cy + l->h / 2 + 2, 2 * r - 8);
}

static void draw_pointer(const nav_view_t *v, int y)
{
	int w = gfx_width(), bottom = ui_layout.hint_y;
	const font_t *s = ui_layout.small, *m = ui_layout.medium;
	ptr_t p;
	pointer_values(v, &p);
	int count = p.ends ? PF_COUNT : PF_END;
	char name[32], fit[32];
	sbuf_t b;
	sb_init(&b, name, sizeof name);
	sb_target(&b, v);
	// Roomy: the name, the ring, the fields under it two a row
	int fields_y = bottom - (count + 1) / 2 * cell_h();
	int avail = fields_y - (y + m->h + 2) - 4;
	if (avail >= 2 * 28) {
		gfx_text_fit(m, name, w, fit, sizeof fit);
		gfx_text(m, 0, y, fit, p.target ? ui_col.fg : ui_col.dim);
		y += m->h + 2;
		int r = avail / 2 < w / 2 - 8 ? avail / 2 : w / 2 - 8;
		pointer_ring(v, &p, w / 2, y + avail / 2 + 2, r);
		(void)fields_cells(v, &p, pointer_field, count, fields_y, bottom);
		return;
	}
	// Small displays: the name, the ring at the right, the fields down the left (their labels where there is room)
	gfx_text_fit(s, name, w, fit, sizeof fit);
	gfx_text(s, 0, y, fit, p.target ? ui_col.fg : ui_col.dim);
	y += s->h + 1;
	int h = bottom - y, d = h < w * 2 / 5 ? h : w * 2 / 5;
	if (d >= 16)
		pointer_ring(v, &p, w - d / 2 - 1, y + h / 2, d / 2 - 1);
	int lw = w - d - 4, rows = h / s->h;
	bool labels = rows >= 2 * count;
	char val[24];
	for (int i = 0; i < count && rows > 0; i++) {
		const char *label = pointer_field(v, &p, i, val, sizeof val);
		if (labels) {
			const font_t *lf = font_for(label, lw, s, ui_layout.tiny);
			gfx_text_fit(lf, label, lw, fit, sizeof fit);
			gfx_text(lf, 0, y + s->h - lf->h, fit, ui_col.dim);
			y += s->h;
			rows--;
		}
		if (rows <= 0)
			break;
		gfx_text_fit(s, val, lw, fit, sizeof fit);
		gfx_text(s, 0, y, fit, ui_col.fg);
		y += s->h;
		rows--;
	}
}

// --- Trip ---

// The day's sun where the radio is (or last was): NAV_SUN_* or -1 with no fix yet
typedef struct {
	int sun;
	uint32_t now, rise, set;	// nav_fix_t.time
} sun_t;

// Milliseconds since the last fix came. The navigation task takes fixes beside the UI's, so one can come after this
// tick took its time: that is none ago (the difference would wrap round to 49 days, a clock 17 hours out, and Home's
// sun line flashing between Sunrise and Daylight left)
static uint32_t since_fix_ms(const nav_view_t *v, uint32_t now_ms)
{
	int32_t d = (int32_t)(now_ms - v->fix_ms);
	return d > 0 ? (uint32_t)d : 0u;
}

static void sun_of(const nav_view_t *v, sun_t *s)
{
	s->sun = -1;
	if (v->pos.time == 0)
		return;
	// the clock runs on from the last fix
	s->now = v->pos.time + since_fix_ms(v, ui_st.now_ms) / 1000u;
	uint32_t when = s->now;
	int8_t q = nav_zone_q(v->set.utc_q, s->now);
	if (q != NAV_UTC_NONE) {
		// the day on the clock: its noon
		int64_t off = (int64_t)q * 900;
		int64_t local = (int64_t)s->now + off;
		when = (uint32_t)(local - local % 86400 + 43200 - off);
	}
	s->sun = nav_sun_times(when, v->pos.lat, v->pos.lon, &s->rise, &s->set);
}

// A time of the day: on the clock (h:mm) with a time zone (the one set, or the build's own: nav_zone_q), else from now
// ("in 2:15", "2:15 ago")
static void sb_when(sbuf_t *b, const nav_view_t *v, uint32_t t, uint32_t now)
{
	int8_t q = nav_zone_q(v->set.utc_q, t);
	if (q != NAV_UTC_NONE) {
		sb_hm(b, (uint32_t)(((int64_t)t + (int64_t)q * 900 + 86400) % 86400));
	} else if (t >= now) {
		sb_str(b, TR(NAV_PART_IN, "in "));
		sb_hm(b, t - now);
	} else {
		sb_hm(b, now - t);
		sb_str(b, TR(PART_AGO, " ago"));
	}
}

enum { TF_SPEED, TF_ODO, TF_MOVING, TF_STOPPED, TF_MOVING_AVG, TF_AVG, TF_MAX_SPEED, TF_DAYLIGHT, TF_SUNRISE,
	TF_SUNSET, TF_COUNT };

static const char *trip_field(const nav_view_t *v, const void *ctx, int i, char *val, size_t n)
{
	static const tr_id_t labels[TF_COUNT] = {
		TRN(NAV_LABEL_SPEED, "Speed"), TRN(NAV_LABEL_TRIP_ODO, "Trip odometer"),
		TRN(NAV_LABEL_MOVING_TIME, "Moving time"), TRN(NAV_LABEL_STOPPED, "Stopped"),
		TRN(NAV_LABEL_MOVING_AVG, "Moving avg"), TRN(NAV_LABEL_OVERALL_AVG, "Overall avg"),
		TRN(NAV_LABEL_MAX_SPEED, "Max speed"), TRN(NAV_LABEL_DAYLIGHT_LEFT, "Daylight left"),
		TRN(NAV_LABEL_SUNRISE, "Sunrise"), TRN(NAV_LABEL_SUNSET, "Sunset"),
	};
	const sun_t *s = ctx;
	const nav_trip_t *t = &v->trip;
	uint32_t all = t->moving_s + t->stopped_s;
	sbuf_t b;
	sb_init(&b, val, n);
	switch (i) {
	case TF_SPEED:
		if (v->fix && v->pos.speed_kmh != NAV_SPEED_NONE)
			sb_kmh(&b, v->pos.speed_kmh);
		else
			sb_str(&b, "--");
		break;
	case TF_ODO: sb_dist(&b, t->odo_m); break;
	case TF_MOVING: sb_hms(&b, t->moving_s); break;
	case TF_STOPPED: sb_hms(&b, t->stopped_s); break;
	case TF_MOVING_AVG: sb_kmh10(&b, t->moving_s != 0 ? (uint32_t)((uint64_t)t->odo_m * 36u / t->moving_s) : 0u); break;
	case TF_AVG: sb_kmh10(&b, all != 0 ? (uint32_t)((uint64_t)t->odo_m * 36u / all) : 0u); break;
	case TF_MAX_SPEED: sb_kmh(&b, t->max_kmh); break;
	case TF_DAYLIGHT:
		// till sunset; before sunrise the whole day's
		if (s->sun == NAV_SUN_UP)
			sb_str(&b, TR(NAV_VALUE_ALL_DAY, "All day"));
		else if (s->sun == NAV_SUN_OK)
			sb_hm(&b, s->now >= s->set ? 0u : s->set - (s->now > s->rise ? s->now : s->rise));
		else if (s->sun == NAV_SUN_DOWN)
			sb_hm(&b, 0);
		else
			sb_str(&b, "--");
		break;
	default:
		if (s->sun == NAV_SUN_OK)
			sb_when(&b, v, i == TF_SUNRISE ? s->rise : s->set, s->now);
		else
			sb_str(&b, "--");
		break;
	}
	return tr(labels[i]);
}

static void draw_trip(const nav_view_t *v, int y)
{
	sun_t s;
	sun_of(v, &s);
	int bottom = ui_layout.hint_y;
	if (fields_cells(v, &s, trip_field, TF_COUNT, y, bottom))
		return;
	static const uint8_t order[TF_COUNT] = { TF_ODO, TF_DAYLIGHT, TF_MOVING, TF_SPEED, TF_MOVING_AVG, TF_SUNSET,
		TF_SUNRISE, TF_MAX_SPEED, TF_STOPPED, TF_AVG };
	fields_rows(v, &s, trip_field, order, TF_COUNT, y, bottom);
}

#if CONFIG_HOME_INFO
// --- Home's rows for someone outdoors (docs/spec/ui.md 2.7), above the hint row: what a weather instrument on the host
// port reads while it sends (CONFIG_WEATHER, docs/spec/weather.md 3.1), then the time, where the radio is, how high,
// and the daylight left while the GPS is on. Where fewer fit, the weather's first, then the first of the GPS's ---

enum { HI_TIME, HI_PLACE, HI_HEIGHT, HI_SUN, HI_COUNT };
enum { HW_TEMP, HW_RH, HW_BARO, HW_COUNT };
#define HI_GAP	4	// above the rows: the line that parts them from the activity lines, and its margins
#define HW_OLD_S	60	// a reading this old (the instrument sends every few seconds): in the warning color, with its age
#define HW_OLD_APRS_S	(20 * 60)	// an APRS station's (it reports every 5 to 15 minutes)

// What ui_home_info_h found, for ui_home_info_draw right after it: the weather's rows and the GPS's, and the reading
// they show
static int hw_n, hg_n;
#if CONFIG_WEATHER
static ui_weather_t hw;
#endif

// The weather's rows now: one for each value the reading has
static int hw_rows(void)
{
#if CONFIG_WEATHER
	if (!ui_svc_weather(&hw))
		return 0;
	return (hw.temp_c10 != INT16_MIN) + (hw.rh10 != 0xFFFFu) + (hw.press_hpa10 != 0 || hw.baro_hpa10 != 0);
#else
	return 0;
#endif
}

// The block's height: the rows, the line over them, and one between the weather's and the GPS's when both are there
static int hi_height(int wx, int gps)
{
	return wx + gps > 0 ? (wx + gps) * ui_layout.small->h + HI_GAP * (wx > 0 && gps > 0 ? 2 : 1) : 0;
}

int ui_home_info_h(const ui_state_t *s, int room)
{
	int fit = (room - HI_GAP) / ui_layout.small->h;
	int wx = fit > 0 ? hw_rows() : 0;
	hw_n = wx < fit ? wx : fit;
	hg_n = 0;
	if (s->gps == UI_GPS_SEARCH || s->gps == UI_GPS_FIX) {	// no GPS, or off: nothing to tell
		hg_n = fit - hw_n > HI_COUNT ? HI_COUNT : fit - hw_n;
		if (hg_n > 0 && hi_height(hw_n, hg_n) > room)
			hg_n--;		// the line between the two takes a row's room
		if (hg_n < 2)
			hg_n = 0;	// the time alone isn't worth the line
	}
	return hi_height(hw_n, hg_n);
}

// One row: the value at the right, its label at the left where a character's gap stays between them: the longest of
// the label's alternates that fits there, or none
static void hi_row(int y, const char *label, const char *value, color_t lc, color_t vc)
{
	const font_t *f = ui_layout.small;
	int w = gfx_width();
	char fit[40];
	gfx_text_fit(f, value, w, fit, sizeof fit);
	int vw = gfx_text_width(f, fit);
	gfx_text(f, w - vw, y, fit, vc);
	bool more = true;
	for (int level = 0; more; level++) {
		gfx_text_alt(label, level, fit, sizeof fit, &more);
		if (gfx_text_width(f, fit) + f->w <= w - vw) {
			gfx_text(f, 0, y, fit, lc);
			break;
		}
	}
}

#if CONFIG_WEATHER
// The weather's rows: the temperature, the humidity, and the pressure reduced to sea level ("Baro", as weather maps
// give it) where the position has a height or an APRS station gave it, else as the instrument reads it. An APRS
// station's reading has the station's call where the first label goes. A reading HW_OLD_S old (an APRS station's
// HW_OLD_APRS_S) is in the warning color, with its age there instead (as Place shows a fix it lost)
static __attribute__((noinline)) void hw_draw(int y, int rows)
{
	bool aprs = hw.from == UI_WX_APRS;
	bool old = hw.age_s >= (uint32_t)(aprs ? HW_OLD_APRS_S : HW_OLD_S);
	color_t lc = old ? ui_col.warn : ui_col.dim, vc = old ? ui_col.warn : ui_col.fg;
	char val[24], age[24];
	bool first = true;
	sbuf_t b;
	for (int i = 0; i < HW_COUNT && rows > 0; i++) {
		const char *name;
		sb_init(&b, val, sizeof val);
		switch (i) {
		case HW_TEMP:
			if (hw.temp_c10 == INT16_MIN)
				continue;
			name = TR(WX_LABEL_TEMPERATURE, TEXT_ALT_OPEN "Temperature" TEXT_ALT_NEXT "Temp" TEXT_ALT_CLOSE);
			sb_fixed(&b, hw.temp_c10, 1);
			sb_str(&b, "\xb0" "C");
			break;
		case HW_RH:
			if (hw.rh10 == 0xFFFFu)
				continue;
			name = TR(WX_LABEL_HUMIDITY, "Humidity");
			sb_u32(&b, (hw.rh10 + 5u) / 10u, 1);
			sb_chr(&b, '%');
			break;
		default:
			if (hw.press_hpa10 == 0 && hw.baro_hpa10 == 0)
				continue;
			name = hw.baro_hpa10 != 0 ? TR(WX_LABEL_BARO, "Baro") :
			       TR(WX_LABEL_STATION, TEXT_ALT_OPEN "Station pressure" TEXT_ALT_NEXT "Pressure" TEXT_ALT_CLOSE);
			sb_fixed(&b, hw.baro_hpa10 != 0 ? hw.baro_hpa10 : hw.press_hpa10, 1);
			sb_str(&b, " hPa");
			break;
		}
		if ((old || aprs) && first) {
			sb_init(&b, age, sizeof age);
			if (old)
				sb_age(&b, hw.age_s * 1000u);
			else
				sb_str(&b, hw.call);
			name = age;
		}
		first = false;
		hi_row(y, name, val, lc, vc);
		y += ui_layout.small->h;
		rows--;
	}
}
#endif

// The GPS's rows, from y: the time, where, how high, the daylight
static void hi_gps(const ui_state_t *s, int y, int rows)
{
	const font_t *f = ui_layout.small;
	nav_view_t v;
	ui_svc_nav_view(&v);
	char val[40], label[24];
	sbuf_t b;
	if (v.pos.time == 0) {
		// no fix since the radio was switched on: no clock and no place yet. The satellites the receiver sees
		// say whether one is on its way
		int lines = 1;
#if CONFIG_GPS_SKY
		ui_position_t p;
		bool sky = ui_svc_position(&p);
		lines += sky ? 1 : 0;
#endif
		y += (rows - lines) * f->h / 2;
		gfx_text(f, 0, y, TR(NAV_WHY_NO_FIX, "No GPS fix yet"), ui_col.dim);
#if CONFIG_GPS_SKY
		if (sky) {
			sb_init(&b, val, sizeof val);
			sb_u32(&b, p.in_view, 1);
			sb_str(&b, TR(GPS_BODY_SEEN, " seen"));
			hi_row(y + f->h, TR(GPS_LABEL_SATS, "Sats"), val, ui_col.dim, ui_col.fg);
		}
#endif
		return;
	}
	// A place the GPS no longer confirms: in the warning color, with how long ago it was where the label goes
	color_t pc = v.fix ? ui_col.fg : ui_col.warn;
	sun_t sun;
	sun_of(&v, &sun);
	for (int i = 0; i < rows && i < HI_COUNT; i++, y += f->h) {
		const char *name = "";
		color_t lc = ui_col.dim, vc = ui_col.fg;
		sb_init(&b, val, sizeof val);
		switch (i) {
		case HI_TIME: {
			// the clock (nav_zone_q: the zone set, or the build's own); UTC, and said so, without one
			int8_t q = nav_zone_q(v.set.utc_q, sun.now);
			name = TR(WORD_TIME, "Time");
			sb_hm(&b, (uint32_t)(((int64_t)sun.now + (q != NAV_UTC_NONE ? q * 900 : 0) + 86400) % 86400));
			if (q == NAV_UTC_NONE)
				sb_str(&b, " UTC");
			break;
		}
		case HI_PLACE: {
			vc = pc;
			if (!v.fix) {
				sb_init(&b, label, sizeof label);
				sb_age(&b, since_fix_ms(&v, s->now_ms));
				name = label;
				lc = pc;
				sb_init(&b, val, sizeof val);
			}
#if CONFIG_NAV_NZ
			// on New Zealand's map grid, to the meter: "E1819337 N5657955"
			int32_t e, n;
			if (nav_nztm(v.pos.lat, v.pos.lon, &e, &n)) {
				if (v.fix)
					name = TR(WORD_GRID, "Grid");
				sb_chr(&b, 'E');
				sb_u32(&b, (uint32_t)e, 7);
				sb_str(&b, " N");
				sb_u32(&b, (uint32_t)n, 7);
				break;
			}
#endif
			sb_coord(&b, v.pos.lat, 'N', 'S');
			sb_chr(&b, ' ');
			sb_coord(&b, v.pos.lon, 'E', 'W');
			break;
		}
		case HI_HEIGHT:
			name = TR(NAV_LABEL_ELEVATION, "Elevation");
			vc = pc;
			sb_alt(&b, v.pos.alt_m);
			break;
		default:
			// till sunset by day; by night when the sun next rises
			name = TR(NAV_LABEL_DAYLIGHT_LEFT, "Daylight left");
			if (sun.sun == NAV_SUN_UP) {
				sb_str(&b, TR(NAV_VALUE_ALL_DAY, "All day"));
			} else if (sun.sun == NAV_SUN_OK && sun.now >= sun.rise && sun.now < sun.set) {
				sb_hm(&b, sun.set - sun.now);
			} else if (sun.sun == NAV_SUN_OK) {
				uint32_t rise = sun.rise, set;
				if (sun.now >= sun.set && nav_sun_times(sun.set + 43200u, v.pos.lat, v.pos.lon, &rise, &set) != NAV_SUN_OK) {
					sb_str(&b, "--");	// the sun stays up or down from tomorrow
					break;
				}
				name = TR(NAV_LABEL_SUNRISE, "Sunrise");
				sb_when(&b, &v, rise, sun.now);
			} else {
				sb_hm(&b, 0);
			}
			break;
		}
		hi_row(y, name, val, lc, vc);
	}
}

// Its own frame: Home's other lines are drawn from the caller's without this one's view and texts under them
__attribute__((noinline)) void ui_home_info_draw(const ui_state_t *s, int y, int h)
{
	if (h != hi_height(hw_n, hg_n))
		return;		// not the height ui_home_info_h gave just before
	gfx_hline(0, y + 1, gfx_width(), ui_col.line);
	y += HI_GAP;
#if CONFIG_WEATHER
	if (hw_n > 0) {
		hw_draw(y, hw_n);
		y += hw_n * ui_layout.small->h;
		if (hg_n > 0) {
			gfx_hline(0, y + 1, gfx_width(), ui_col.line);
			y += HI_GAP;
		}
	}
#endif
	if (hg_n > 0)
		hi_gps(s, y, hg_n);
}
#endif

// --- Elevation ---

// The profile: heights over the way, the track's newest points (the newest at the right) or a course's points from
// its start. Two passes over the same points: the range, then the drawing
typedef struct {
	bool draw, from_right;
	int32_t lat, lon;	// the point before
	bool have;
	uint32_t along;		// the way to here, m
	uint16_t heights;	// points that had one
	int32_t lo, hi;		// their range
	// the second pass: the plot
	uint32_t total;
	int x0, y0, w, h;
	int32_t base, span;	// the height at the plot's foot, and its range
	bool have_px;
	int px, py;
} prof_t;

static int prof_y(const prof_t *p, int32_t alt)
{
	return p->y0 + p->h - 1 - (int)((int64_t)(alt - p->base) * (p->h - 1) / p->span);
}

static int prof_x(const prof_t *p, uint32_t along)
{
	int x = p->total != 0 ? (int)((uint64_t)along * (uint32_t)(p->w - 1) / p->total) : 0;
	return p->x0 + (p->from_right ? p->w - 1 - x : x);
}

static void prof_point(prof_t *p, int32_t lat, int32_t lon, int16_t alt)
{
	if (p->have)
		p->along += nav_distance_m(p->lat, p->lon, lat, lon);
	p->have = true;
	p->lat = lat;
	p->lon = lon;
	if (alt == NAV_ALT_NONE)
		return;	// a point without a height: the line runs on to the next one with one
	if (!p->draw) {
		p->heights++;
		p->lo = alt < p->lo ? alt : p->lo;
		p->hi = alt > p->hi ? alt : p->hi;
		return;
	}
	int x = prof_x(p, p->along), y = prof_y(p, alt);
	if (p->have_px) {
		// the ground under the line, then the line
		int xa = p->px < x ? p->px : x, xb = p->px < x ? x : p->px, foot = p->y0 + p->h - 1;
		for (int xi = xa; xi <= xb; xi++) {
			int yi = xb == xa ? y : p->py + (y - p->py) * (xi - p->px) / (x - p->px);
			gfx_vline(xi, yi, foot - yi + 1, ui_col.line);
		}
		seg(p->px, p->py, x, y, track_color(), 0);
		seg(p->px, p->py - 1, x, y - 1, track_color(), 0);
	}
	p->have_px = true;
	p->px = x;
	p->py = y;
}

static bool prof_track(const nav_point_t *pt, void *ctx)
{
	prof_point(ctx, pt->lat, pt->lon, pt->alt_m);
	return true;
}

static bool prof_route(int32_t lat, int32_t lon, int16_t alt, void *ctx)
{
	prof_point(ctx, lat, lon, alt);
	return true;
}

// One pass over the profile's points
static void prof_pass(prof_t *p, bool course)
{
	p->have = p->have_px = false;
	p->along = 0;
	if (course)
		(void)ui_svc_nav_route_each(prof_route, p);
	else
		(void)ui_svc_nav_track_each(MAP_POINTS, prof_track, p);
}

enum { EF_ALT, EF_ASCENT, EF_DESCENT, EF_MAX, EF_COUNT };

static const char *elev_field(const nav_view_t *v, const void *ctx, int i, char *val, size_t n)
{
	static const tr_id_t labels[EF_COUNT] = {
		TRN(NAV_LABEL_ELEVATION, "Elevation"), TRN(NAV_LABEL_ASCENT, "Ascent"),
		TRN(NAV_LABEL_DESCENT, "Descent"), TRN(NAV_LABEL_MAX_ELEVATION, "Max elevation"),
	};
	(void)ctx;
	sbuf_t b;
	sb_init(&b, val, n);
	switch (i) {
	case EF_ALT: sb_alt(&b, v->fix ? v->pos.alt_m : NAV_ALT_NONE); break;
	case EF_ASCENT: sb_alt(&b, (int32_t)v->trip.ascent_m); break;
	case EF_DESCENT: sb_alt(&b, (int32_t)v->trip.descent_m); break;
	default: sb_alt(&b, v->trip.alt_max); break;
	}
	return tr(labels[i]);
}

static void draw_elev(const nav_view_t *v, int y)
{
	int w = gfx_width(), bottom = ui_layout.hint_y;
	const font_t *f = ui_layout.tiny;
	int fy = bottom - 2 * cell_h();
	int top = y + 2, foot = fy - f->h - 4;
	if (foot - top < 24) {
		// small displays: the numbers alone
		static const uint8_t order[EF_COUNT] = { EF_ALT, EF_ASCENT, EF_DESCENT, EF_MAX };
		if (!fields_cells(v, NULL, elev_field, EF_COUNT, y, bottom))
			fields_rows(v, NULL, elev_field, order, EF_COUNT, y, bottom);
		return;
	}
	(void)fields_cells(v, NULL, elev_field, EF_COUNT, fy, bottom);
	// The points: a course's while following one (when two of them have heights), else the track's
	prof_t p;
	memset(&p, 0, sizeof p);
	p.lo = INT32_MAX;
	p.hi = INT32_MIN;
	bool course = v->target.kind == NAV_TARGET_COURSE;
	if (course)
		prof_pass(&p, true);
	if (p.heights < 2) {
		course = false;
		p.heights = 0;
		p.lo = INT32_MAX;
		p.hi = INT32_MIN;
		prof_pass(&p, false);
	}
	if (p.heights < 2 || p.along == 0) {
		const char *why = TR(NAV_EMPTY_PROFILE, "No heights yet");
		gfx_text(font_for(why, w, ui_layout.small, f), 0, top, why, ui_col.dim);
		return;
	}
	// The plot: a range of at least PROFILE_MIN_M about the heights, the labels at its left and under it
	char lo[12], hi[12], way[12];
	sbuf_t b;
	int32_t span = p.hi - p.lo, base = p.lo;
	if (span < PROFILE_MIN_M) {
		base -= (PROFILE_MIN_M - span) / 2;
		span = PROFILE_MIN_M;
	}
	sb_init(&b, hi, sizeof hi);
	sb_alt(&b, base + span);
	sb_init(&b, lo, sizeof lo);
	sb_alt(&b, base);
	sb_init(&b, way, sizeof way);
	sb_dist(&b, p.along);
	int lw = gfx_text_width(f, hi) > gfx_text_width(f, lo) ? gfx_text_width(f, hi) : gfx_text_width(f, lo);
	p.x0 = lw + 3;
	p.y0 = top;
	p.w = w - p.x0;
	p.h = foot - top;
	p.base = base;
	p.span = span;
	p.total = p.along;
	p.from_right = !course;
	p.draw = true;
	clip_x0 = p.x0;
	clip_y0 = p.y0;
	clip_x1 = p.x0 + p.w - 1;
	clip_y1 = p.y0 + p.h - 1;
	gfx_clip(p.x0, p.y0, p.w, p.h);
	prof_pass(&p, course);
	// where the radio is on it: the track's newest end, or how far along the course it has come
	if (v->fix && v->pos.alt_m != NAV_ALT_NONE) {
		int x = p.from_right ? p.x0 + p.w - 1 : p.x0;
		if (course && v->target.rest_m != NAV_REST_UNKNOWN) {
			uint32_t to_end = nav_distance_m(v->pos.lat, v->pos.lon, v->target.lat, v->target.lon) +
					  v->target.rest_m;
			x = prof_x(&p, to_end < p.total ? p.total - to_end : 0);
		}
		int ym = prof_y(&p, v->pos.alt_m);
		disc(x, ym < p.y0 ? p.y0 : ym > foot ? foot : ym, 3, ui_col.fg);
	}
	gfx_clip_off();
	gfx_vline(p.x0 - 1, p.y0, p.h, ui_col.dim);
	gfx_hline(p.x0 - 1, foot, p.w + 1, ui_col.dim);
	gfx_text(f, 0, p.y0, hi, ui_col.dim);
	gfx_text(f, 0, foot - f->h, lo, ui_col.dim);
	const char *what = course ? v->target.course : TR(NAV_BODY_TRACK_PROFILE, "Track");
	gfx_text(f, p.x0, foot + 2, what, ui_col.dim);
	gfx_text(f, w - gfx_text_width(f, way), foot + 2, way, ui_col.dim);
}

// --- The pages ---

typedef struct {
	const nav_view_t *v;
	int y, bottom, row_h;
	uint32_t now_t;		// now as nav_fix_t.time (0: not known)
} aprs_rows_t;

// A row for each station shown, at its newest position: an arrow to it, its callsign, how far (dim after 15 minutes)
static bool aprs_row(const nav_aprs_pt_t *p, void *ctx)
{
	aprs_rows_t *a = ctx;
	bool first;
	if (a->y + a->row_h > a->bottom)
		return false;
	if (pick_station(p, &first) == APRS_SHOWN || !first)
		return true;	// an older position of one listed, or one left out
	const nav_view_t *v = a->v;
	const font_t *f = ui_layout.small;
	int w = gfx_width(), r = a->row_h / 2 - 2, ty = a->y + (a->row_h - f->h) / 2;
	color_t c = a->now_t != 0 && a->now_t > p->time + 900u ? ui_col.dim : ui_col.fg;
	char dist[16], fit[NAV_APRS_CALL_LEN + 4];
	sbuf_t b;
	sb_init(&b, dist, sizeof dist);
	if (v->fix) {
		bool ahead = v->moving && v->pos.course != NAV_COURSE_NONE;
		int deg = (int)nav_bearing(v->pos.lat, v->pos.lon, p->lat, p->lon) - (ahead ? (int)v->pos.course : 0);
		arrow(r + 1, a->y + a->row_h / 2, r, deg, c);
		sb_dist(&b, nav_distance_m(v->pos.lat, v->pos.lon, p->lat, p->lon));
	} else {
		sb_str(&b, "--");
	}
	int dw = gfx_text_width(f, dist), x = 2 * r + 6;
	gfx_text(f, w - dw - 1, ty, dist, c);
	gfx_text_fit(f, p->call, w - dw - x - 4, fit, sizeof fit);
	gfx_text(f, x, ty, fit, c);
	a->y += a->row_h;
	return true;
}

// The APRS page: the stations shown (as the map's), the newest heard first. Arrows with the way the radio goes up while
// it moves (as the pointer's), else north up: the line above them says which
static __attribute__((noinline)) void draw_aprs(const nav_view_t *v, int y)
{
	const font_t *f = ui_layout.small;
	bool ahead = v->fix && v->moving && v->pos.course != NAV_COURSE_NONE;
	gfx_text(f, 0, y, ahead ? TR(NAV_VALUE_TRACK_UP, "Track up") : TR(NAV_VALUE_NORTH_UP, "North up"), ui_col.dim);
	aprs_rows_t a;
	memset(&a, 0, sizeof a);
	a.v = v;
	a.y = y + f->h + 2;
	a.bottom = ui_layout.hint_y;
	a.row_h = f->h + 6 > 14 ? f->h + 6 : 14;
	if (v->pos.time != 0)
		a.now_t = v->pos.time + since_fix_ms(v, ui_st.now_ms) / 1000u;
	pick_start(v);
	(void)ui_svc_nav_aprs_each(ui_st.now_ms, aprs_back_s(v), aprs_row, &a);
	if (pick.n == 0)
		gfx_text(f, 0, a.y + 2, TR(NAV_EMPTY_APRS_RANGE, "No stations in range yet"), ui_col.dim);
}

// The map's own colors, in the palette before any text (a 16-color panel: gfx_reserve): the header's anti-aliased
// edges then take the entries left and not those the marks drawn last need. Only what this frame may draw: the
// contour lines at the scale the last frame had
static void map_reserve(const nav_view_t *v)
{
	gfx_reserve(track_color());
	gfx_reserve(wpt_color());
#if CONFIG_NAV_BASEMAP
	gfx_reserve(bm_water_fill());
	gfx_reserve(bm_water());
#endif
	if (heard_map())
		gfx_reserve(aprs_color());	// the stations heard, and the name by the crosshair
#if CONFIG_NAV_TOPO
	if (!v->set.topo_hidden && zoom_m[zoom_shown] <= TOPO_SCALE_MAX && topo_open(NULL)) {
		gfx_reserve(topo_color(false));
		gfx_reserve(topo_color(true));
	}
#endif
}

static void nav_draw(void)
{
	nav_view_t v;
	heard_done();
	ui_svc_nav_view(&v);
	gfx_clear(ui_col.bg);
	if (v.ready && (page == PG_MAP || (page == PG_APRS && !v.set.aprs)))
		map_reserve(&v);
	// the heard map titled as the screens it came from
	int y = ui_draw_top(ui_view(), &ui_st, heard_map() ? TR(APRS_TITLE_HEARD, "Heard") : TR(NAV_TITLE_PREFIX, "Nav"),
			    tr(page_names[page])) + 2;
	if (!v.ready) {
		gfx_text(ui_layout.small, 0, y, TR(NAV_WHY_NO_STORAGE, "No navigation storage"), ui_col.warn);
	} else {
		switch (page) {
		case PG_POINTER: draw_pointer(&v, y); break;
		case PG_TRIP: draw_trip(&v, y); break;
		case PG_ELEV: draw_elev(&v, y); break;
		case PG_APRS:
			if (v.set.aprs) {
				draw_aprs(&v, y);
				break;
			}
			page = PG_MAP;	// turned off while on its page
			draw_map(&v, y);
			break;
		default: draw_map(&v, y); break;
		}
	}
	ui_draw_bottom(&ui_st, panning ? TR(NAV_HINT_PAN, "OK go to  5 center") :
		page == PG_MAP ? TR(NAV_HINT_MAP, "Up Dn zoom  OK mark  # menu") :
		TR(NAV_HINT_PAGE, "< > page  OK mark  # menu"));
	ui_draw_banner(&ui_st);
}

// Up / Down on the map: closer or wider, from what Auto showed when it was on
static void zoom_step(int dir)
{
	int z = zoom_shown + dir;
	if (z >= 0 && z < NAV_ZOOM_COUNT) {
		ui_svc_nav_set_zoom((uint8_t)z);
		map_moved();
	}
	ui_dirty();
}

// The panning speeds (nav_settings_t.pan, 1 to NAV_PAN_MAX): a press of 2 4 6 8 moves the map this many eighths of the
// scale bar, from an eighth to four bars; half the bar until 7 / 9 change it
static const uint8_t pan_eighths[NAV_PAN_MAX] = { 1, 2, 3, 4, 6, 8, 12, 16, 24, 32 };

static uint8_t pan_level(uint8_t pan)
{
	return pan >= NAV_PAN_MIN && pan <= NAV_PAN_MAX ? pan : (uint8_t)NAV_PAN_DEFAULT;
}

// A press's step at the scale drawn, in decimeters
static uint32_t pan_step_dm(uint8_t pan)
{
	return zoom_m[zoom_shown] * 10u * pan_eighths[pan_level(pan) - 1u] / 8u;
}

// 7 / 9 on the map: the panning speed one down or up, shown a moment ("Pan speed 5/10, 375 m")
static void pan_speed(int d)
{
	nav_view_t v;
	ui_svc_nav_view(&v);
	nav_settings_t s = v.set;
	int p = pan_level(s.pan) + d;
	if (p >= (int)NAV_PAN_MIN && p <= (int)NAV_PAN_MAX) {
		s.pan = (uint8_t)p;
		ui_svc_nav_set_settings(&s);
	} else {
		p = pan_level(s.pan);	// at the end already: shown as it is
	}
	static char t[40];
	sbuf_t b;
	sb_init(&b, t, sizeof t);
	sb_str(&b, TR(NAV_TOAST_PAN_SPEED, "Pan speed "));
	sb_u32(&b, (uint32_t)p, 1);
	sb_chr(&b, '/');
	sb_u32(&b, NAV_PAN_MAX, 1);
	sb_str(&b, ", ");
	sb_dist(&b, (pan_step_dm((uint8_t)p) + 5u) / 10u);
	ui_toast(t);
}

// The map moved off the radio: 2 4 6 8 move it a step of the panning speed, OK goes to the crosshair at its center, a
// long OK marks a waypoint there, 5 puts it back on the radio. Nothing else does: it stays moved while the pages,
// their menus or other screens are open, and the map comes back where it was (with a reminder, ui_navigate_tick)
static bool pan_key(const input_event_t *ev)
{
	bool press = ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_REPEAT;
	int dx = 0, dy = 0;
	if (press && ev->action == ACT_DIGIT_2)
		dy = 1;
	else if (press && ev->action == ACT_DIGIT_8)
		dy = -1;
	else if (press && ev->action == ACT_DIGIT_4)
		dx = -1;
	else if (press && ev->action == ACT_DIGIT_6)
		dx = 1;
	if (dx != 0 || dy != 0) {
		nav_view_t v;
		ui_svc_nav_view(&v);
		int32_t step_dm = (int32_t)pan_step_dm(v.set.pan);
		nav_move(pan_lat, pan_lon, dx * step_dm, dy * step_dm, &pan_lat, &pan_lon);
		pan_name[0] = '\0';	// off the place shown
		map_moved();
		ui_dirty();
		return true;
	}
	if (press && (ev->action == ACT_NAV_UP || ev->action == ACT_NAV_DOWN)) {
		zoom_step(ev->action == ACT_NAV_UP ? -1 : 1);
		return true;
	}
	if (ev->action == ACT_SELECT && ev->gesture == GESTURE_PRESS) {
		ui_svc_nav_goto_point(pan_lat, pan_lon, pan_name[0] ? pan_name : TR(NAV_NAME_MAP_POINT, "Map point"));
		open_page(PG_POINTER);
		if (pan_name[0])
			toast2(TR(NAV_TOAST_GOING_TO, "Going to "), pan_name);
		else
			ui_toast(TR(NAV_TOAST_GOING_POINT, "Going to the map point"));
		return true;
	}
	if (ev->action == ACT_SELECT && ev->gesture == GESTURE_LONG) {
		const char *name = pan_name[0] ? pan_name : NULL;
		mark_done(ui_svc_nav_mark_at(pan_lat, pan_lon, name), name);
		return true;
	}
	if (ev->gesture == GESTURE_PRESS && ev->action == ACT_DIGIT_5) {
		panning = false;
		pan_name[0] = '\0';
		ui_dirty();
		return true;
	}
	return false;	// the pages' keys: another page, the menu, Back (the map stays where it was moved)
}

static bool nav_key(const input_event_t *ev)
{
	if (panning && page == PG_MAP && pan_key(ev))
		return true;
	bool press = ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_REPEAT;
	int dir = 0;
	if (ev->action == ACT_ENC_STEP) {
		dir = ev->value > 0 ? 1 : ev->value < 0 ? -1 : 0;
	} else if (press && ev->action == ACT_NAV_RIGHT) {
		dir = 1;
	} else if (press && ev->action == ACT_NAV_LEFT) {
		dir = -1;
	} else if (press && (ev->action == ACT_NAV_UP || ev->action == ACT_NAV_DOWN)) {
		if (page != PG_MAP) {
			dir = ev->action == ACT_NAV_DOWN ? 1 : -1;
		} else {
			zoom_step(ev->action == ACT_NAV_UP ? -1 : 1);	// up: closer
			return true;
		}
	} else if (press && page == PG_MAP && (ev->action == ACT_DIGIT_7 || ev->action == ACT_DIGIT_9)) {
		pan_speed(ev->action == ACT_DIGIT_9 ? 1 : -1);	// the map stays where it is
		return true;
	} else if (press && page == PG_MAP && (ev->action == ACT_DIGIT_2 || ev->action == ACT_DIGIT_4 ||
						ev->action == ACT_DIGIT_6 || ev->action == ACT_DIGIT_8)) {
		// 2 4 6 8 move the map off the radio, from where it is centered now (5 puts it back)
		nav_view_t v;
		ui_svc_nav_view(&v);
		if (v.ready && map_center(&v, &pan_lat, &pan_lon)) {
			panning = true;
			(void)pan_key(ev);
		}
		return true;
	} else if (ev->gesture == GESTURE_PRESS && page == PG_MAP && heard_map() &&
		   (ev->action == ACT_DIGIT_1 || ev->action == ACT_DIGIT_3)) {
		// the APRS map: 3 the next station heard, 1 the one before, the map put on it
		if (!heard_step(ev->action == ACT_DIGIT_3 ? 1 : -1))
			ui_toast(TR(APRS_TOAST_NO_POSITIONS, "No station has sent a position"));
		return true;
	} else if (ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9) {
		return true;	// the pages turn with Left / Right; on the map 5 is already on the radio
	} else if (ev->action == ACT_SELECT && ev->gesture == GESTURE_PRESS) {
		mark(NULL);
		return true;
	} else if (ev->action == ACT_SELECT && ev->gesture == GESTURE_LONG) {
		mark_named();
		return true;
	} else if (ev->action == ACT_CONTEXT && ev->gesture == GESTURE_PRESS) {
		ui_push(SCR_NAV_MENU, 0);
		return true;
	}
	if (dir == 0)
		return false;
	page = page_step(page, dir);
	ui_dirty();
	return true;
}

static void nav_enter(void)
{
	heard_done();
	if (ui_frame()->arg == 0)
		page = PG_MAP;	// from the GPS screen: the map (a side key or the menu set the page first, arg 1)
}

const ui_scr_def_t ui_nav_screen = {
	.name = "nav", .flags = SF_FIELD, .key = nav_key, .draw = nav_draw, .enter = nav_enter,
};

// --- The menu (#) ---

// Satellites last, without a digit
enum { M_LOG, M_WPTS, M_COURSES, M_MARK, M_TRACBACK, M_START, M_STOP, M_CLEAR, M_TRIP, M_SETTINGS, M_SATS, M_COUNT };

static uint16_t menu_count(void)
{
	return CONFIG_GPS_SKY ? M_COUNT : M_COUNT - 1;
}

static void menu_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[M_COUNT] = {
		TRN(NAV_ROW_RECORD_TRACKS, "Record tracks"), TRN(NAV_ROW_WAYPOINTS, "Waypoints"),
		TRN(NAV_ROW_COURSES, "Courses"), TRN(NAV_ROW_MARK, "Mark waypoint"), TRN(NAV_ROW_TRACBACK, "TracBack"),
		TRN(NAV_ROW_BACK_TO_START, "Back to start"), TRN(NAV_ROW_STOP, "Stop navigation"),
		TRN(NAV_ROW_CLEAR_TRACK, "Clear track"), TRN(NAV_ROW_RESET_TRIP, "Reset trip"),
		TRN(TITLE_SETTINGS, "Settings"), TRN(NAV_ROW_SATELLITES, "Satellites"),
	};
	if (i >= M_COUNT)
		return;
	nav_view_t v;
	ui_svc_nav_view(&v);
	str_copy(it->label, sizeof it->label, tr(names[i]));
	item_num_set(it, (uint16_t)(i + 1u));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	switch (i) {
	case M_WPTS:
		sb_u32(&b, v.wpt_count, 1);
		break;
	case M_COURSES:
		sb_u32(&b, v.course_count, 1);
		break;
	case M_MARK:
		if (!v.fix)
			it->flags |= UI_ITEM_DIM;
		break;
	case M_TRACBACK:
	case M_START:
		if (v.points == 0 || (i == M_TRACBACK && !v.fix))
			it->flags |= UI_ITEM_DIM;
		break;
	case M_STOP:
		if (v.target.kind == NAV_TARGET_NONE)
			it->flags |= UI_ITEM_DIM;
		else if (v.target.kind == NAV_TARGET_COURSE)
			sb_str(&b, v.target.course);
		else
			sb_target(&b, &v);
		break;
	case M_LOG:
		sb_str(&b, v.log_on ? TR(VALUE_YES, "Yes") : TR(VALUE_NO, "No"));
		break;
	case M_CLEAR:
		sb_u32(&b, v.points, 1);
		sb_str(&b, TR(NAV_VALUE_POINTS, " points"));
		break;
	default:
		break;
	}
	if (!v.ready && i != M_SATS)
		it->flags |= UI_ITEM_DIM;
}

static void menu_select(uint16_t i, bool hold)
{
	(void)hold;
	nav_view_t v;
	ui_svc_nav_view(&v);
	if (!v.ready && i != M_SATS) {
		toast_error(NAV_ERR_OFF);
		return;
	}
	switch (i) {
	case M_WPTS:
		replace(SCR_NAV_WPTS, 0);
		break;
	case M_COURSES:
		replace(SCR_NAV_COURSES, 0);
		break;
	case M_MARK:
		mark(NULL);
		break;
	case M_TRACBACK:
		// back along the track, point by point (Back to start goes straight)
		if (v.points == 0) {
			ui_toast(TR(NAV_TOAST_NO_TRACK, "No track yet"));
		} else if (!v.fix) {
			toast_error(NAV_ERR_NO_FIX);
		} else if (ui_svc_nav_tracback()) {
			open_page(PG_POINTER);
			ui_toast(TR(NAV_TOAST_TRACBACK, "Back along the track"));
		}
		break;
	case M_START: {
		nav_point_t p;
		if (!ui_svc_nav_track_oldest(&p)) {
			ui_toast(TR(NAV_TOAST_NO_TRACK, "No track yet"));
			break;
		}
		ui_svc_nav_goto_point(p.lat, p.lon, TR(NAV_NAME_START, "Start"));
		open_page(PG_POINTER);
		ui_toast(TR(NAV_TOAST_GOING_START, "Going back to the start"));
		break;
	}
	case M_STOP:
		if (v.target.kind != NAV_TARGET_NONE) {
			ui_svc_nav_stop();
			ui_toast(TR(NAV_TOAST_STOPPED, "Navigation stopped"));
		}
		break;
	case M_LOG:
		ui_svc_nav_set_log(!v.log_on);
		ui_toast(!v.log_on ? TR(NAV_TOAST_RECORDING, "Recording tracks") :
				     TR(NAV_TOAST_NOT_RECORDING, "Not recording tracks"));
		break;
	case M_CLEAR:
		replace(SCR_NAV_CONFIRM, CONFIRM_CLEAR);
		break;
	case M_TRIP:
		replace(SCR_NAV_CONFIRM, CONFIRM_TRIP);
		break;
	case M_SETTINGS:
		replace(SCR_NAV_SETTINGS, 0);
		break;
#if CONFIG_GPS_SKY
	case M_SATS:
		// The GPS pages in place of these (OK there comes back): they are one level, not one on the other
		ui_pop();
		if (ui_frame()->scr == SCR_NAV)
			replace(SCR_GPS, 0);
		else
			ui_push(SCR_GPS, 0);
		break;
#endif
	default:
		break;
	}
}

const ui_scr_def_t ui_nav_menu_screen = {
	.name = "nav-menu", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(NAV_TITLE_NAVIGATION, "Navigation"),
	.hint = TRN(HINT_OK_CHOOSE_BACK_CANCELS, "OK choose  Back cancel"),
	.count = menu_count, .item = menu_item, .select = menu_select,
};

// --- Waypoints, nearest first (the list, and the picker that adds one to a course) ---

static uint16_t wl_slot[LIST_MAX];
static uint32_t wl_key[LIST_MAX];	// the distance (with a fix) or 0xFFFF minus the number (newest first)
static uint8_t wl_n;
static bool wl_by_dist;
static int32_t wl_lat, wl_lon;
static uint16_t wl_count_seen;
static uint32_t wl_built_ms;

// The target is this waypoint or course (the view in a frame of its own, off the rows' deeper reads)
static bool __attribute__((noinline)) going_to(uint8_t kind, uint16_t number)
{
	nav_view_t v;
	ui_svc_nav_view(&v);
	return v.target.kind == kind && v.target.number == number;
}

static bool wl_add(const nav_wpt_t *w, void *ctx)
{
	(void)ctx;
	uint32_t key = wl_by_dist ? nav_distance_m(wl_lat, wl_lon, w->lat, w->lon) : 0xFFFFu - w->number;
	if (wl_n == LIST_MAX && key >= wl_key[LIST_MAX - 1])
		return true;
	uint8_t i = wl_n < LIST_MAX ? wl_n : (uint8_t)(LIST_MAX - 1);
	while (i > 0 && wl_key[i - 1] > key) {
		wl_key[i] = wl_key[i - 1];
		wl_slot[i] = wl_slot[i - 1];
		i--;
	}
	wl_key[i] = key;
	wl_slot[i] = w->slot;
	if (wl_n < LIST_MAX)
		wl_n++;
	return true;
}

// The view's waypoint count, and where the radio is (wl_lat, wl_lon when it has a fix): in a frame of its own, so the
// view isn't on the stack under the walk through the waypoints (the ui task's stack is tight)
static uint16_t __attribute__((noinline)) wl_where(bool *fix)
{
	nav_view_t v;
	ui_svc_nav_view(&v);
	*fix = v.fix;
	wl_lat = v.pos.lat;
	wl_lon = v.pos.lon;
	return v.wpt_count;
}

static void wl_build(bool force)
{
	bool fix;
	uint16_t count = wl_where(&fix);
	if (!force && count == wl_count_seen && ui_st.now_ms - wl_built_ms < 3000u)
		return;
	wl_n = 0;
	wl_by_dist = fix;
	(void)ui_svc_nav_wpt_each(wl_add, NULL);
	wl_count_seen = count;
	wl_built_ms = ui_st.now_ms;
}

// Row i's waypoint; false when it isn't there (moved: the rows are read again)
static bool wl_get(uint16_t i, nav_wpt_t *w)
{
	if (i < wl_n && ui_svc_nav_wpt_at(wl_slot[i], w))
		return true;
	wl_build(true);	// it moved (a rename, a compaction): read where they are now
	return i < wl_n && ui_svc_nav_wpt_at(wl_slot[i], w);
}

static uint16_t wpts_count(void)
{
	wl_build(false);
	return wl_n;
}

static void wpts_item(uint16_t i, ui_item_t *it)
{
	nav_wpt_t w;
	if (!wl_get(i, &w))
		return;
	str_copy(it->label, sizeof it->label, w.name);
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	if (wl_by_dist)
		sb_range(&b, wl_key[i], nav_bearing(wl_lat, wl_lon, w.lat, w.lon));
	if (going_to(NAV_TARGET_WPT, w.number))
		it->flags |= UI_ITEM_TEMP;	// the one gone to: its dot
}

static void go_to(uint16_t number, const char *name)
{
	if (!ui_svc_nav_goto_wpt(number))
		return;	// the tick tells why
	open_page(PG_POINTER);
	toast2(TR(NAV_TOAST_GOING_TO, "Going to "), name);
}

static void wpts_select(uint16_t i, bool hold)
{
	(void)hold;
	nav_wpt_t w;
	if (wl_get(i, &w))
		go_to(w.number, w.name);
}

static void wpts_context(uint16_t i)
{
	nav_wpt_t w;
	if (wl_get(i, &w))
		ui_push(SCR_NAV_WPT, w.number);
}

static void wpts_enter(void)
{
	wl_build(true);
}

const ui_scr_def_t ui_nav_wpts_screen = {
	.name = "nav-wpts", .flags = SF_LIST, .prefix = TRN(NAV_ROW_WAYPOINTS, "Waypoints"),
	.hint = TRN(NAV_HINT_WAYPOINTS, "OK go to  # more  Back"),
	.empty = TRN(NAV_EMPTY_WAYPOINTS, "No waypoints yet. OK on the map marks one."),
	.count = wpts_count, .item = wpts_item, .select = wpts_select, .context = wpts_context, .enter = wpts_enter,
};

// The course open, again: its page in place of the screen on top, keeping the copy (and the focus on row focus)
static void cs_reopen(uint16_t focus)
{
	cs_keep = true;
	replace(SCR_NAV_COURSE, cs.number);
	ui_frame()->focus = focus;
	ui_dirty();
}

static void courses_reopen(uint16_t number);

static uint16_t ca_actions(void);

// Write the course open back: false (the tick says why) when the request can't be made now
static bool cs_save(void)
{
	return ui_svc_nav_course_save(&cs) != 0;
}

static void pick_select(uint16_t i, bool hold)
{
	(void)hold;
	nav_wpt_t w;
	if (!wl_get(i, &w))
		return;
	if (cs.count >= NAV_COURSE_POINTS) {
		ui_toast(TR(NAV_TOAST_COURSE_FULL, "A course has 50 points at most"));
		return;
	}
	cs.points[cs.count] = w.number;
	cs_slot[cs.count] = w.slot;
	cs.count++;
	if (!cs_save())
		cs.count--;
	cs_reopen((uint16_t)(ca_actions() + cs.count - 1u));
	toast2(TR(NAV_TOAST_ADDED, "Added "), w.name);
}

static bool pick_key(const input_event_t *ev)
{
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
		cs_reopen(0);	// back to the course, not past it
		return true;
	}
	return false;
}

const ui_scr_def_t ui_nav_pick_screen = {
	.name = "nav-pick", .flags = SF_LIST, .prefix = TRN(NAV_ROW_ADD_POINT, "Add waypoint"),
	.hint = TRN(NAV_HINT_PICK, "OK add  Back"),
	.empty = TRN(NAV_EMPTY_WAYPOINTS, "No waypoints yet. OK on the map marks one."),
	.count = wpts_count, .item = wpts_item, .select = pick_select, .key = pick_key, .enter = wpts_enter,
};

// --- One waypoint ---

enum { WA_GOTO, WA_RENAME, WA_DELETE, WA_DIST, WA_LAT, WA_LON, WA_ALT, WA_COUNT };
static nav_wpt_t wa;
static bool wa_ok;
static uint32_t wa_serial;

static void wa_read(void)
{
	nav_view_t v;
	ui_svc_nav_view(&v);
	if (wa_ok && v.serial == wa_serial && wa.number == ui_frame()->arg)
		return;
	wa_serial = v.serial;
	wa_ok = ui_svc_nav_wpt_find(ui_frame()->arg, &wa);
}

// The rows this build has: Rename needs the name editor
static uint16_t wa_row(uint16_t i)
{
	return !CONFIG_CHANNEL_EDIT && i >= WA_RENAME ? (uint16_t)(i + 1u) : i;
}

static uint16_t wa_count(void)
{
	wa_read();
	return wa_ok ? (uint16_t)(CONFIG_CHANNEL_EDIT ? WA_COUNT : WA_COUNT - 1) : 0;
}

static void wa_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[WA_COUNT] = {
		TRN(NAV_ROW_GO_TO, "Go to"), TRN(NAV_ROW_RENAME, "Rename"), TRN(NAV_ROW_DELETE, "Delete"),
		TRN(NAV_LABEL_DISTANCE, "Distance"), TRN(NAV_LABEL_LATITUDE, "Latitude"),
		TRN(NAV_LABEL_LONGITUDE, "Longitude"), TRN(NAV_LABEL_ELEVATION, "Elevation"),
	};
	uint16_t r = wa_row(i);
	if (r >= WA_COUNT || !wa_ok)
		return;
	str_copy(it->label, sizeof it->label, tr(names[r]));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	if (r <= WA_DELETE) {
		item_num_set(it, (uint16_t)(i + 1u));
		if (r == WA_DELETE)
			it->flags |= UI_ITEM_WARN;
		return;
	}
	it->flags |= UI_ITEM_INFO;
	nav_view_t v;
	ui_svc_nav_view(&v);
	switch (r) {
	case WA_DIST:
		if (v.fix)
			sb_range(&b, nav_distance_m(v.pos.lat, v.pos.lon, wa.lat, wa.lon),
				 nav_bearing(v.pos.lat, v.pos.lon, wa.lat, wa.lon));
		else
			sb_str(&b, "--");
		break;
	case WA_LAT:
		sb_coord(&b, wa.lat, 'N', 'S');
		break;
	case WA_LON:
		sb_coord(&b, wa.lon, 'E', 'W');
		break;
	default:
		sb_alt(&b, wa.alt_m);
		break;
	}
}

#if CONFIG_CHANNEL_EDIT
static void renamed(void)
{
	if (name_buf[0] != '\0' && ui_svc_nav_wpt_rename(name_number, name_buf))
		ui_toast(TR(NAV_TOAST_RENAMED, "Renamed"));
}
#endif

static void wa_select(uint16_t i, bool hold)
{
	(void)hold;
	if (!wa_ok)
		return;
	switch (wa_row(i)) {
	case WA_GOTO:
		go_to(wa.number, wa.name);
		break;
#if CONFIG_CHANNEL_EDIT
	case WA_RENAME:
		str_copy(name_buf, sizeof name_buf, wa.name);
		name_number = wa.number;
		ui_pop();	// the name editor in place of this page: done, the list
		ui_menus_name_text(name_buf, NAV_NAME_LEN, renamed);
		break;
#endif
	case WA_DELETE:
		confirm_number = wa.number;
		replace(SCR_NAV_CONFIRM, CONFIRM_DELETE);
		break;
	default:
		break;
	}
}

static const char *wa_title(void)
{
	return wa_ok ? wa.name : "";
}

static void wa_enter(void)
{
	wa_ok = false;
	wa_read();
}

const ui_scr_def_t ui_nav_wpt_screen = {
	.name = "nav-wpt", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(NAV_TITLE_WAYPOINT, "Waypoint"),
	.hint = TRN(HINT_OK_CHOOSE_BACK_CANCELS, "OK choose  Back cancel"),
	.empty = TRN(NAV_WHY_NOT_FOUND, "Waypoint not found"),
	.count = wa_count, .item = wa_item, .select = wa_select, .title = wa_title, .enter = wa_enter,
};

// --- Courses, by number (the first row makes one) ---

static uint8_t cl_slot[NAV_COURSE_MAX];
static uint16_t cl_num[NAV_COURSE_MAX];
static uint8_t cl_n;
static uint8_t cl_seen = 0xFFu;		// the course count the rows were read at

static bool cl_add(const nav_course_brief_t *c, void *ctx)
{
	(void)ctx;
	if (cl_n == NAV_COURSE_MAX)
		return false;
	uint8_t i = cl_n++;
	while (i > 0 && cl_num[i - 1] > c->number) {
		cl_num[i] = cl_num[i - 1];
		cl_slot[i] = cl_slot[i - 1];
		i--;
	}
	cl_num[i] = c->number;
	cl_slot[i] = (uint8_t)c->slot;
	return true;
}

static uint8_t __attribute__((noinline)) course_count(void)
{
	nav_view_t v;
	ui_svc_nav_view(&v);
	return v.course_count;
}

static void cl_build(bool force)
{
	uint8_t count = course_count();
	if (!force && count == cl_seen)
		return;
	cl_n = 0;
	(void)ui_svc_nav_course_each(cl_add, NULL);
	cl_seen = count;
}

// Course row i (after the first): false when it isn't there (written again elsewhere: the rows are read again)
static bool cl_get(uint16_t i, nav_course_brief_t *c)
{
	if (i < cl_n && ui_svc_nav_course_brief(cl_slot[i], c) && c->number == cl_num[i])
		return true;
	cl_build(true);
	return i < cl_n && ui_svc_nav_course_brief(cl_slot[i], c);
}

static uint16_t courses_count(void)
{
	cl_build(false);
	return (uint16_t)(cl_n + 1u);
}

static void courses_item(uint16_t i, ui_item_t *it)
{
	nav_course_brief_t c;
	if (i == 0) {
		str_copy(it->label, sizeof it->label, TR(NAV_ROW_NEW_COURSE, "New course"));
		return;
	}
	if (!cl_get((uint16_t)(i - 1u), &c))
		return;
	str_copy(it->label, sizeof it->label, c.name);
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	sb_u32(&b, c.count, 1);
	sb_str(&b, TR(NAV_VALUE_POINTS, " points"));
	if (going_to(NAV_TARGET_COURSE, c.number))
		it->flags |= UI_ITEM_TEMP;	// the one followed: its dot
}

static void follow(uint16_t number, uint8_t count, bool reverse, const char *name)
{
	if (count == 0) {
		ui_toast(TR(NAV_TOAST_COURSE_EMPTY, "No waypoints in it yet"));
		return;
	}
	if (!ui_svc_nav_goto_course(number, reverse))
		return;	// the tick tells why
	open_page(PG_POINTER);
	toast2(TR(NAV_TOAST_FOLLOWING, "Following "), name);
}

// A new course, empty, named after the number it will get; then its page, to add its waypoints
static void new_course(void)
{
	uint16_t n = 1;
	for (uint8_t i = 0; i < cl_n && cl_num[i] == n; i++)
		n++;
	memset(&cs, 0, sizeof cs);
	sbuf_t b;
	sb_init(&b, cs.name, sizeof cs.name);
	sb_str(&b, TR(NAV_NAME_COURSE, "Course "));
	sb_u32(&b, n, 1);
	cs.number = ui_svc_nav_course_save(&cs);
	if (cs.number == 0)
		return;	// full or busy: the tick tells
	cs_ok = true;
	for (uint8_t i = 0; i < NAV_COURSE_POINTS; i++)
		cs_slot[i] = NO_SLOT;
	cs_reopen(CA_ADD);
}

static void courses_select(uint16_t i, bool hold)
{
	(void)hold;
	nav_course_brief_t c;
	if (i == 0)
		new_course();
	else if (cl_get((uint16_t)(i - 1u), &c))
		follow(c.number, c.count, false, c.name);
}

// A course's page in place of the list, so that a waypoint's actions over it are still within the UI's five levels;
// Back there puts the list back
static void courses_context(uint16_t i)
{
	nav_course_brief_t c;
	if (i > 0 && cl_get((uint16_t)(i - 1u), &c))
		replace(SCR_NAV_COURSE, c.number);
}

// The list in place of a course's page, on that course
static void courses_reopen(uint16_t number)
{
	replace(SCR_NAV_COURSES, 0);
	for (uint8_t i = 0; i < cl_n; i++) {
		if (cl_num[i] == number)
			ui_frame()->focus = (uint16_t)(i + 1u);
	}
	ui_dirty();
}

static void courses_enter(void)
{
	cl_build(true);
}

const ui_scr_def_t ui_nav_courses_screen = {
	.name = "nav-courses", .flags = SF_LIST, .prefix = TRN(NAV_ROW_COURSES, "Courses"),
	.hint = TRN(NAV_HINT_COURSES, "OK follow  # more  Back"),
	.count = courses_count, .item = courses_item, .select = courses_select, .context = courses_context,
	.enter = courses_enter,
};

// --- One course: its actions, then its waypoints in order ---

static uint16_t ca_actions(void)
{
	return CONFIG_CHANNEL_EDIT ? CA_COUNT : CA_COUNT - 1;
}

static uint16_t ca_row(uint16_t i)
{
	return !CONFIG_CHANNEL_EDIT && i >= CA_RENAME ? (uint16_t)(i + 1u) : i;
}

static bool cs_map_add(const nav_wpt_t *w, void *ctx)
{
	(void)ctx;
	for (uint8_t i = 0; i < cs.count; i++) {
		if (cs.points[i] == w->number)
			cs_slot[i] = w->slot;
	}
	return true;
}

// Where the course's waypoints are now: one pass over the waypoints, at most every 2 s for a row that misses (a
// waypoint gone)
static void cs_map(bool force)
{
	if (!force && ui_st.now_ms - cs_mapped_ms < 2000u)
		return;
	cs_mapped_ms = ui_st.now_ms;
	for (uint8_t i = 0; i < NAV_COURSE_POINTS; i++)
		cs_slot[i] = NO_SLOT;
	(void)ui_svc_nav_wpt_each(cs_map_add, NULL);
}

// The course's point k: its waypoint; false when it's gone
static bool cs_wpt(uint8_t k, nav_wpt_t *w)
{
	if (k >= cs.count)
		return false;
	if (cs_slot[k] != NO_SLOT && ui_svc_nav_wpt_at(cs_slot[k], w) && w->number == cs.points[k])
		return true;
	cs_map(false);
	return cs_slot[k] != NO_SLOT && ui_svc_nav_wpt_at(cs_slot[k], w) && w->number == cs.points[k];
}

static uint16_t ca_count(void)
{
	return cs_ok ? (uint16_t)(ca_actions() + cs.count) : 0;
}

static void ca_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[CA_COUNT] = {
		TRN(NAV_ROW_FOLLOW, "Follow"), TRN(NAV_ROW_FOLLOW_REVERSE, "Follow in reverse"),
		TRN(NAV_ROW_ADD_POINT, "Add waypoint"), TRN(NAV_ROW_RENAME, "Rename"), TRN(NAV_ROW_DELETE, "Delete"),
	};
	if (!cs_ok)
		return;
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	if (i < ca_actions()) {
		uint16_t r = ca_row(i);
		str_copy(it->label, sizeof it->label, tr(names[r]));
		item_num_set(it, (uint16_t)(i + 1u));
		if (r == CA_DELETE)
			it->flags |= UI_ITEM_WARN;
		if ((r == CA_FOLLOW || r == CA_REVERSE) && cs.count == 0)
			it->flags |= UI_ITEM_DIM;
		if (r == CA_ADD) {
			sb_u32(&b, cs.count, 1);
			sb_str(&b, TR(NAV_VALUE_POINTS, " points"));
		}
		return;
	}
	// a waypoint: its name, and the way from the one before
	uint8_t k = (uint8_t)(i - ca_actions());
	nav_wpt_t w;
	bool before = k > 0 && cs_wpt((uint8_t)(k - 1u), &w);
	int32_t lat = before ? w.lat : 0, lon = before ? w.lon : 0;
	if (!cs_wpt(k, &w)) {
		str_copy(it->label, sizeof it->label, "---");
		it->flags |= UI_ITEM_DIM;
		return;
	}
	str_copy(it->label, sizeof it->label, w.name);
	if (before)
		sb_dist(&b, nav_distance_m(lat, lon, w.lat, w.lon));
}

#if CONFIG_CHANNEL_EDIT
static void course_renamed(void)
{
	if (name_buf[0] == '\0')
		return;
	str_copy(cs.name, sizeof cs.name, name_buf);
	if (cs_save())
		ui_toast(TR(NAV_TOAST_RENAMED, "Renamed"));
}
#endif

static void ca_select(uint16_t i, bool hold)
{
	(void)hold;
	if (!cs_ok)
		return;
	if (i >= ca_actions()) {
		ui_push(SCR_NAV_COURSE_PT, (uint16_t)(i - ca_actions()));
		return;
	}
	switch (ca_row(i)) {
	case CA_FOLLOW:
	case CA_REVERSE:
		follow(cs.number, cs.count, ca_row(i) == CA_REVERSE, cs.name);
		break;
	case CA_ADD:
		if (cs.count >= NAV_COURSE_POINTS)
			ui_toast(TR(NAV_TOAST_COURSE_FULL, "A course has 50 points at most"));
		else
			replace(SCR_NAV_PICK, 0);	// the picker in place of this page: it comes back here
		break;
#if CONFIG_CHANNEL_EDIT
	case CA_RENAME:
		str_copy(name_buf, sizeof name_buf, cs.name);
		courses_reopen(cs.number);	// the name editor over the list: done, the list
		ui_menus_name_text(name_buf, NAV_NAME_LEN, course_renamed);
		break;
#endif
	default:
		confirm_number = cs.number;
		courses_reopen(cs.number);	// the question over the list: answered, the list
		ui_push(SCR_NAV_CONFIRM, CONFIRM_COURSE);
		break;
	}
}

static bool ca_key(const input_event_t *ev)
{
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
		courses_reopen(cs.number);
		return true;
	}
	return false;
}

static const char *ca_title(void)
{
	return cs_ok ? cs.name : "";
}

static void ca_enter(void)
{
	// the copy stays when it was just made or changed here (the flash may not have it yet), else read now
	if (!(cs_keep && cs_ok && cs.number == ui_frame()->arg)) {
		cs_ok = ui_svc_nav_course_find(ui_frame()->arg, &cs);
		if (cs_ok)
			cs_map(true);
	}
	cs_keep = false;
}

const ui_scr_def_t ui_nav_course_screen = {
	.name = "nav-course", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(NAV_TITLE_COURSE, "Course"),
	.hint = TRN(HINT_OK_CHOOSE_BACK, "OK choose  Back"),
	.empty = TRN(NAV_WHY_NO_COURSE, "Course not found"),
	.count = ca_count, .item = ca_item, .select = ca_select, .title = ca_title, .key = ca_key, .enter = ca_enter,
};

// --- One of the course's waypoints (arg: its place): move it, take it out, go to it ---

enum { CP_UP, CP_DOWN, CP_REMOVE, CP_GOTO, CP_COUNT };

static uint16_t cp_count(void)
{
	return cs_ok && ui_frame()->arg < cs.count ? CP_COUNT : 0;
}

static void cp_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[CP_COUNT] = {
		TRN(NAV_ROW_MOVE_UP, "Move up"), TRN(NAV_ROW_MOVE_DOWN, "Move down"),
		TRN(NAV_ROW_REMOVE, "Take out of the course"), TRN(NAV_ROW_GO_TO, "Go to"),
	};
	uint16_t k = ui_frame()->arg;
	if (i >= CP_COUNT)
		return;
	str_copy(it->label, sizeof it->label, tr(names[i]));
	item_num_set(it, (uint16_t)(i + 1u));
	if ((i == CP_UP && k == 0) || (i == CP_DOWN && k + 1u >= cs.count))
		it->flags |= UI_ITEM_DIM;
	if (i == CP_REMOVE)
		it->flags |= UI_ITEM_WARN;
}

static void cp_select(uint16_t i, bool hold)
{
	(void)hold;
	uint8_t k = (uint8_t)ui_frame()->arg, to = k;
	if (!cs_ok || k >= cs.count)
		return;
	if (i == CP_GOTO) {
		nav_wpt_t w;
		if (cs_wpt(k, &w))
			go_to(w.number, w.name);
		return;
	}
	if ((i == CP_UP && k == 0) || (i == CP_DOWN && k + 1u >= cs.count))
		return;
	if (i == CP_REMOVE) {
		for (uint8_t j = k; j + 1u < cs.count; j++) {
			cs.points[j] = cs.points[j + 1u];
			cs_slot[j] = cs_slot[j + 1u];
		}
		cs.count--;
		to = k < cs.count ? k : (uint8_t)(cs.count > 0 ? cs.count - 1u : 0u);
	} else {
		to = i == CP_UP ? (uint8_t)(k - 1u) : (uint8_t)(k + 1u);
		uint16_t p = cs.points[k], s = cs_slot[k];
		cs.points[k] = cs.points[to];
		cs_slot[k] = cs_slot[to];
		cs.points[to] = p;
		cs_slot[to] = s;
	}
	(void)cs_save();
	// back to the course, on the waypoint moved (or the one after the one taken out)
	ui_pop();
	ui_frame()->focus = cs.count > 0 ? (uint16_t)(ca_actions() + to) : (uint16_t)CA_ADD;
	ui_dirty();
}

// Its name, in the waypoint page's copy (that page and this one are never open together: wa_read reads its own again)
static const char *cp_title(void)
{
	return cs_wpt((uint8_t)ui_frame()->arg, &wa) ? wa.name : "";
}

const ui_scr_def_t ui_nav_course_pt_screen = {
	.name = "nav-course-pt", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(NAV_TITLE_WAYPOINT, "Waypoint"),
	.hint = TRN(HINT_OK_CHOOSE_BACK, "OK choose  Back"),
	.count = cp_count, .item = cp_item, .select = cp_select, .title = cp_title,
};

// --- Settings: north, the map's way up, Auto zoom, the time zone (sunrise and sunset on the clock), the track log's
// spacing, other stations heard on APRS (on the map or not, which, how far from the radio, how long ago), and what
// the map shows ---

// ST_NAMES: with the basemap; ST_TOPO: with the height grids, the last row
enum { ST_NORTH, ST_VARIATION, ST_MAP, ST_AUTO_ZOOM, ST_ZONE, ST_LOG, ST_APRS, ST_APRS_HEARD, ST_APRS_RANGE,
	ST_APRS_OLD, ST_NAMES, ST_TOPO, ST_COUNT };
static int8_t st_edit = -1;	// the row Up / Down change now (-1: none)

// APRS stations on (and room for their log): APRS heard, APRS range and Old APRS tracks are theirs
static bool aprs_on(const nav_view_t *v)
{
	return v->set.aprs && v->aprs_capacity != 0;
}

// A row the build has
static bool st_there(uint16_t r)
{
	return (r != ST_NAMES || CONFIG_NAV_BASEMAP) && (r != ST_TOPO || CONFIG_NAV_TOPO);
}

static uint16_t st_count(void)
{
	uint16_t n = 0;
	for (uint16_t r = 0; r < ST_COUNT; r++)
		n += st_there(r) ? 1u : 0u;
	return n;
}

// The row at a place in the list: the rows of what the build leaves out are passed over
static uint16_t st_row(uint16_t i)
{
	for (uint16_t r = 0; r < ST_COUNT; r++)
		if (st_there(r) && i-- == 0)
			return r;
	return ST_COUNT;
}

static void st_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[ST_COUNT] = {
		TRN(NAV_ROW_NORTH, "North"), TRN(NAV_ROW_VARIATION, "Magnetic variation"),
		TRN(NAV_ROW_MAP_UP, "Map up"), TRN(NAV_ROW_AUTO_ZOOM, "Auto zoom"), TRN(NAV_ROW_TIME_ZONE, "Time zone"),
		TRN(NAV_ROW_TRACK_SPACING, "Track spacing"), TRN(NAV_ROW_APRS_STATIONS, "APRS stations"),
		TRN(NAV_ROW_APRS_HEARD, "APRS heard"), TRN(NAV_ROW_APRS_RANGE, "APRS range"),
		TRN(NAV_ROW_OLD_APRS, "Old APRS tracks"),
		TRN(NAV_ROW_MAP_NAMES, "Map names"), TRN(NAV_ROW_CONTOURS, "Contour lines"),
	};
	item_num_set(it, (uint16_t)(i + 1u));
	i = st_row(i);
	if (i >= ST_COUNT)
		return;
	nav_view_t v;
	ui_svc_nav_view(&v);
	str_copy(it->label, sizeof it->label, tr(names[i]));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	switch (i) {
	case ST_NORTH:
		sb_str(&b, v.set.magnetic ? TR(NAV_VALUE_MAGNETIC, "Magnetic") : TR(NAV_VALUE_TRUE, "True"));
		break;
	case ST_VARIATION: {
		int var = v.set.variation;
		sb_u32(&b, (uint32_t)(var < 0 ? -var : var), 1);
		sb_chr(&b, '\xb0');
		if (var != 0) {
			sb_chr(&b, ' ');
			sb_chr(&b, var < 0 ? 'W' : 'E');
		}
		if (!v.set.magnetic)
			it->flags |= UI_ITEM_DIM;
		break;
	}
	case ST_MAP:
		sb_str(&b, v.set.track_up ? TR(NAV_VALUE_TRACK_UP, "Track up") : TR(NAV_VALUE_NORTH_UP, "North up"));
		break;
	case ST_AUTO_ZOOM:
		sb_str(&b, v.zoom == NAV_ZOOM_AUTO ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	case ST_LOG:
		sb_dist(&b, v.set.log_m);	// a point once this far from the last
		break;
	case ST_APRS:
		sb_str(&b, v.set.aprs ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		if (v.aprs_capacity == 0)
			it->flags |= UI_ITEM_DIM;
		break;
	case ST_APRS_HEARD:
		sb_str(&b, v.set.aprs_simplex ? TR(NAV_VALUE_SIMPLEX, "Simplex") : TR(NAV_VALUE_APRS_ALL, "All"));
		if (!aprs_on(&v))
			it->flags |= UI_ITEM_DIM;
		break;
	case ST_APRS_RANGE:
		sb_u32(&b, v.set.aprs_range * (NAV_APRS_RANGE_STEP_M / 1000u), 1);
		sb_str(&b, " km");
		if (!aprs_on(&v))
			it->flags |= UI_ITEM_DIM;
		break;
	case ST_APRS_OLD:
		sb_str(&b, v.set.aprs_old ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		if (!aprs_on(&v))
			it->flags |= UI_ITEM_DIM;
		break;
	case ST_NAMES:
		sb_str(&b, v.set.names_hidden ? TR(VALUE_OFF, "Off") : TR(VALUE_ON, "On"));
		break;
#if CONFIG_NAV_TOPO
	case ST_TOPO:
		// the lines come from a file loaded into the radio: without it there are none to show
		if (!topo_open(NULL)) {
			sb_str(&b, TR(NAV_VALUE_NOT_LOADED, "Not loaded"));
			it->flags |= UI_ITEM_DIM;
		} else {
			sb_str(&b, v.set.topo_hidden ? TR(VALUE_OFF, "Off") : TR(VALUE_ON, "On"));
		}
		break;
#endif
	default:
		if (v.set.utc_q == NAV_UTC_NONE) {
			// a build with a clock of its own (nav_zone_q): that country's, which changes its hour itself
			sb_str(&b, CONFIG_NAV_NZ ? TR(NAV_VALUE_ZONE_NZ, "NZ time") : TR(VALUE_NOT_SET, "Not set"));
		} else {
			int q = v.set.utc_q;
			sb_str(&b, "UTC");
			sb_chr(&b, q < 0 ? '-' : '+');
			q = q < 0 ? -q : q;
			sb_u32(&b, (uint32_t)q / 4u, 1);
			sb_chr(&b, ':');
			sb_u32(&b, (uint32_t)q % 4u * 15u, 2);
		}
		break;
	}
	if (st_edit == (int8_t)i)
		it->flags = (uint8_t)((it->flags & ~UI_ITEM_DIM) | UI_ITEM_EDIT);
}

static void st_select(uint16_t i, bool hold)
{
	(void)hold;
	i = st_row(i);
	nav_view_t v;
	ui_svc_nav_view(&v);
	nav_settings_t s = v.set;
	if (st_edit >= 0) {
		st_edit = -1;	// OK ends a change
		ui_dirty();
		return;
	}
	switch (i) {
	case ST_NORTH:
		s.magnetic = !s.magnetic;
		break;
	case ST_VARIATION:
		if (!s.magnetic) {
			ui_toast(TR(NAV_TOAST_TRUE_NORTH, "North is true north: no variation"));
			return;
		}
		st_edit = ST_VARIATION;
		break;
	case ST_MAP:
		s.track_up = !s.track_up;
		break;
	case ST_AUTO_ZOOM:
		ui_svc_nav_set_zoom(v.zoom == NAV_ZOOM_AUTO ? zoom_shown : NAV_ZOOM_AUTO);
		ui_dirty();
		return;
	case ST_LOG:
		st_edit = ST_LOG;
		ui_dirty();
		return;
	case ST_APRS:
		if (v.aprs_capacity == 0) {
			ui_toast(TR(NAV_WHY_NO_APRS_LOG, "No room for APRS here"));
			return;
		}
		s.aprs = !s.aprs;
		ui_toast(s.aprs ? TR(NAV_TOAST_APRS_ON, "APRS stations on") :
			 TR(NAV_TOAST_APRS_OFF, "APRS stations off"));
		break;
#if CONFIG_NAV_TOPO
	case ST_TOPO:
		if (!topo_open(NULL)) {
			ui_toast(TR(NAV_WHY_NO_CONTOURS, "No height map in this radio"));
			return;
		}
		s.topo_hidden = !s.topo_hidden;
		break;
#endif
	case ST_NAMES:
		s.names_hidden = !s.names_hidden;	// the towns', peaks' and huts' names; the symbols and heights stay
		ui_toast(s.names_hidden ? TR(NAV_TOAST_NAMES_OFF, "Map names off") :
			 TR(NAV_TOAST_NAMES_ON, "Map names on"));
		break;
	case ST_APRS_HEARD:
	case ST_APRS_RANGE:
	case ST_APRS_OLD:
		if (!aprs_on(&v)) {
			ui_toast(TR(NAV_TOAST_APRS_OFF, "APRS stations off"));
			return;
		}
		if (i == ST_APRS_HEARD) {
			s.aprs_simplex = !s.aprs_simplex;	// Simplex: heard direct only; All: through digipeaters too
		} else if (i == ST_APRS_OLD) {
			s.aprs_old = !s.aprs_old;
			ui_toast(s.aprs_old ? TR(NAV_TOAST_OLD_APRS_ON, "All APRS tracks shown") :
				 TR(NAV_TOAST_OLD_APRS_OFF, "APRS tracks of the last day"));
		} else {
			st_edit = ST_APRS_RANGE;
			ui_dirty();
			return;
		}
		break;
	default:
		// not set yet: the whole hours the longitude gives, to start the change from. Where not set is a clock
		// of its own (CONFIG_NAV_NZ) it stays until Up or Down leaves it
		if (!CONFIG_NAV_NZ && s.utc_q == NAV_UTC_NONE) {
			int32_t lon = v.pos.time != 0 ? v.pos.lon : 0;
			s.utc_q = (int8_t)((lon >= 0 ? lon + 75000000 : lon - 75000000) / 150000000 * 4);
		}
		st_edit = ST_ZONE;
		break;
	}
	ui_svc_nav_set_settings(&s);
	ui_dirty();
}

static bool st_key(const input_event_t *ev)
{
	if (st_edit < 0)
		return false;
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
		st_edit = -1;	// the change stays: it is made as it goes
		ui_dirty();
		return true;
	}
	bool press = ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_REPEAT;
	int d;
	if (ev->action == ACT_ENC_STEP)
		d = ev->value > 0 ? 1 : ev->value < 0 ? -1 : 0;
	else if (press && (ev->action == ACT_NAV_UP || ev->action == ACT_NAV_RIGHT))
		d = 1;
	else if (press && (ev->action == ACT_NAV_DOWN || ev->action == ACT_NAV_LEFT))
		d = -1;
	else
		return false;	// OK: st_select ends the change
	nav_view_t v;
	ui_svc_nav_view(&v);
	nav_settings_t s = v.set;
	if (st_edit == ST_VARIATION) {
		int n = s.variation + d;
		if (n >= -90 && n <= 90)
			s.variation = (int8_t)n;
	} else if (st_edit == ST_LOG) {
		// 15 to 50 m, 5 m a step: wider spacing holds a longer trip, closer a finer line
		int n = s.log_m + d * (int)NAV_LOG_M_STEP;
		if (n >= (int)NAV_LOG_M_MIN && n <= (int)NAV_LOG_M_MAX)
			s.log_m = (uint8_t)n;
	} else if (st_edit == ST_APRS_RANGE) {
		// 10 to 100 km, 10 km a step, then 50 km a step to 250 km (in tens of km: 10, 15, 20, 25)
		int r = s.aprs_range, n;
		if (d > 0)
			n = r < 10 ? r + 1 : r + 5 - r % 5;
		else
			n = r <= 10 ? r - 1 : (r % 5 ? r - r % 5 : r - 5);
		if (n >= 1 && n <= (int)NAV_APRS_RANGE_MAX)
			s.aprs_range = (uint8_t)n;
	} else {
		// UTC-12:00 .. UTC+14:00 a quarter of an hour a step; below the first, not set
#if CONFIG_NAV_NZ
		// ... which is New Zealand's own clock, a step past either end: Down from it reaches UTC+14:00 and
		// New Zealand's two hours a few steps on, Up from UTC+14:00 comes back to it
		int n = (s.utc_q == NAV_UTC_NONE ? (d > 0 ? -49 : 57) : s.utc_q) + d;
		s.utc_q = n < -48 || n > 56 ? NAV_UTC_NONE : (int8_t)n;
#else
		int n = (s.utc_q == NAV_UTC_NONE ? -49 : s.utc_q) + d;
		s.utc_q = n < -48 ? NAV_UTC_NONE : (int8_t)(n > 56 ? 56 : n);
#endif
	}
	ui_svc_nav_set_settings(&s);
	ui_dirty();
	return true;
}

static const char *st_hint(void)
{
	return st_edit >= 0 ? TR(NAV_HINT_CHANGE, "Up Dn change  OK done") : TR(HINT_OK_CHANGE_BACK, "OK change  Back");
}

static void st_enter(void)
{
	st_edit = -1;
}

const ui_scr_def_t ui_nav_settings_screen = {
	.name = "nav-settings", .flags = SF_LIST | SF_NUMBERED | SF_HINT_FN, .prefix = TRN(TITLE_SETTINGS, "Settings"),
	.hint_fn = st_hint,
	.count = st_count, .item = st_item, .select = st_select, .key = st_key, .enter = st_enter,
};

// The list pages' text above their rows (Memory, the nearly full alert, a yes / no): one is drawn at a time
static char nav_body[120];

// --- Memory (Settings > My radio): what navigation's area has free, and deleting what it made. Each delete asks first
// (the yes / no below, over this page, which shows the new counts once the housekeeping task has done it) ---

enum { MEM_DEL_WPTS, MEM_DEL_COURSES, MEM_DEL_TRACK, MEM_DEL_APRS, MEM_COUNT };

static uint16_t mem_count(void) { return MEM_COUNT; }

static void mem_free(sbuf_t *b, tr_id_t what, uint32_t used, uint32_t max)
{
	sb_str(b, tr(what));
	sb_chr(b, ' ');
	sb_u32(b, used < max ? max - used : 0u, 1);
	sb_str(b, TR(NAV_VALUE_FREE, " free"));
	sb_chr(b, '\n');
}

// What is free, a line each (text above the rows: list rows that can't be picked would scroll out of reach on the
// small displays, above the first that can)
static const char *mem_body(void)
{
	char *t = nav_body;
	nav_view_t v;
	ui_svc_nav_view(&v);
	if (!v.ready)
		return TR(NAV_WHY_NO_STORAGE, "No navigation storage");
	sbuf_t b;
	sb_init(&b, t, sizeof nav_body);
	mem_free(&b, TRN(NAV_ROW_WAYPOINTS, "Waypoints"), v.wpt_count, NAV_WPT_MAX);
	mem_free(&b, TRN(NAV_ROW_COURSES, "Courses"), v.course_count, NAV_COURSE_MAX);
	sb_str(&b, TR(NAV_BODY_TRACK_PROFILE, "Track"));
	sb_chr(&b, ' ');
	if (v.capacity == 0) {
		sb_str(&b, "--");
		return t;
	}
	uint32_t left = v.capacity > v.points ? v.capacity - v.points : 0u;
	sb_u32(&b, (uint32_t)((uint64_t)left * 100u / v.capacity), 1);	// rounded down: 99% until the track is empty
	sb_chr(&b, '%');
	sb_str(&b, TR(NAV_VALUE_FREE, " free"));
	// the points left a track spacing apart: about how far it logs before the oldest points go
	sb_str(&b, ", ~");
	sb_dist(&b, left * v.set.log_m);
	if (v.aprs_capacity != 0) {
		// other stations' tracks (2.5): a ring of their own, its share free
		uint32_t used = v.aprs_points < v.aprs_capacity ? v.aprs_points : v.aprs_capacity;
		sb_chr(&b, '\n');
		sb_str(&b, TR(NAV_BODY_APRS_TRACKS, "APRS tracks"));
		sb_chr(&b, ' ');
		sb_u32(&b, (v.aprs_capacity - used) * 100u / v.aprs_capacity, 1);
		sb_chr(&b, '%');
		sb_str(&b, TR(NAV_VALUE_FREE, " free"));
	}
	return t;
}

static void mem_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[MEM_COUNT] = { TRN(NAV_ROW_DELETE_WAYPOINTS, "Delete waypoints"),
		TRN(NAV_ROW_DELETE_COURSES, "Delete courses"), TRN(NAV_ROW_DELETE_TRACK, "Delete track"),
		TRN(NAV_ROW_DELETE_APRS, "Delete APRS tracks") };
	if (i >= MEM_COUNT)
		return;
	str_copy(it->label, sizeof it->label, tr(names[i]));
	item_num_set(it, (uint16_t)(i + 1u));
	nav_view_t v;
	ui_svc_nav_view(&v);
	it->flags |= v.ready && (i != MEM_DEL_APRS || v.aprs_capacity != 0) ? UI_ITEM_WARN : UI_ITEM_DIM;
}

static void mem_select(uint16_t i, bool hold)
{
	(void)hold;
	static const uint8_t ask[MEM_COUNT] = { CONFIRM_WPTS, CONFIRM_COURSES, CONFIRM_TRACK, CONFIRM_APRS };
	if (i >= MEM_COUNT)
		return;
	nav_view_t v;
	ui_svc_nav_view(&v);
	if (!v.ready)
		ui_toast(TR(NAV_WHY_NO_STORAGE, "No navigation storage"));
	else if (i == MEM_DEL_APRS && v.aprs_capacity == 0)
		ui_toast(TR(NAV_WHY_NO_APRS_LOG, "No room for APRS here"));
	else
		ui_push(SCR_NAV_CONFIRM, ask[i]);
}

const ui_scr_def_t ui_nav_memory_screen = {
	.name = "nav-memory", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(NAV_TITLE_MEMORY, "Memory"),
	.hint = TRN(NAV_HINT_MEMORY, "OK delete  Back"),
	.count = mem_count, .item = mem_item, .select = mem_select, .body = mem_body,
};

// --- The nearly full alert (ui_navigate_tick): what is nearly full, then Delete nothing (first, P7), the oldest quarter
// of the track, or the oldest waypoints ---

enum { FULL_KEEP, FULL_WHY, FULL_TRACK, FULL_WPTS, FULL_APRS, FULL_ALL, FULL_COUNT };

static uint16_t full_count(void) { return FULL_COUNT; }

static void full_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[FULL_COUNT] = { TRN(NAV_ROW_DO_NOT_DELETE, "Do not delete"), TR_NONE,
		TRN(NAV_ROW_DELETE_OLD_TRACK, "Delete old track"), TRN(NAV_ROW_DELETE_OLD_WAYPOINTS, "Delete old waypoints"),
		TRN(NAV_ROW_DELETE_OLD_APRS, "Delete old APRS"), TRN(NAV_ROW_DELETE_ALL, "Delete all") };
	if (i >= FULL_COUNT)
		return;
	if (i == FULL_WHY) {
		// what Do not delete leaves: a dim line under it
		nav_view_t v;
		ui_svc_nav_view(&v);
		sbuf_t b;
		sb_init(&b, it->label, sizeof it->label);
		if (track_nearly_full(&v)) {
			sb_str(&b, TR(NAV_INFO_OVERWRITES_OLD_TRACK, "Overwrites old track"));
		} else if (aprs_nearly_full(&v)) {
			sb_str(&b, TR(NAV_INFO_OVERWRITES_OLD_APRS, "Overwrites old APRS"));
		} else {
			sb_str(&b, TR(NAV_INFO_MARKING_STOPS, "Marking stops at "));
			sb_u32(&b, NAV_WPT_MAX, 1);
		}
		it->flags |= UI_ITEM_INFO;
		return;
	}
	str_copy(it->label, sizeof it->label, tr(names[i]));
	item_num_set(it, i == FULL_KEEP ? 1u : i);	// 1, then 2 to 5 past the line under it
	if (i != FULL_KEEP)
		it->flags |= UI_ITEM_WARN;
}

static void full_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i == FULL_ALL) {
		replace(SCR_NAV_CONFIRM, CONFIRM_ALL);	// everything: asked once more (P7)
		return;
	}
	ui_pop();
	if (i == FULL_TRACK && ui_svc_nav_track_trim())
		ui_toast(TR(NAV_TOAST_OLD_TRACK_DELETED, "Old track deleted"));
	else if (i == FULL_WPTS && ui_svc_nav_wpt_trim())
		ui_toast(TR(NAV_TOAST_OLD_WAYPOINTS_DELETED, "Old waypoints deleted"));
	else if (i == FULL_APRS && ui_svc_nav_aprs_trim())
		ui_toast(TR(NAV_TOAST_OLD_APRS_DELETED, "Old APRS tracks deleted"));
}

static const char *full_body(void)
{
	char *t = nav_body;
	nav_view_t v;
	ui_svc_nav_view(&v);
	sbuf_t b;
	sb_init(&b, t, sizeof nav_body);
	if (track_nearly_full(&v)) {
		uint64_t pct = (uint64_t)v.points * 100u / v.capacity;
		sb_str(&b, TR(NAV_BODY_TRACK_FULL, "Track log "));
		sb_u32(&b, pct < 100u ? (uint32_t)pct : 100u, 1);
		sb_str(&b, TR(NAV_BODY_PCT_FULL, "% full"));
		sb_chr(&b, '\n');
	}
	if (wpts_nearly_full(&v)) {
		sb_str(&b, TR(NAV_ROW_WAYPOINTS, "Waypoints"));
		sb_chr(&b, ' ');
		sb_u32(&b, v.wpt_count, 1);
		sb_chr(&b, '/');
		sb_u32(&b, NAV_WPT_MAX, 1);
		sb_str(&b, TR(NAV_BODY_WAYPOINTS_USED, " used"));
		sb_chr(&b, '\n');
	}
	if (aprs_nearly_full(&v)) {
		uint64_t pct = (uint64_t)v.aprs_points * 100u / v.aprs_capacity;
		sb_str(&b, TR(NAV_BODY_APRS_TRACKS, "APRS tracks"));
		sb_chr(&b, ' ');
		sb_u32(&b, pct < 100u ? (uint32_t)pct : 100u, 1);
		sb_str(&b, TR(NAV_BODY_PCT_FULL, "% full"));
	}
	return t;
}

const ui_scr_def_t ui_nav_full_screen = {
	.name = "nav-full", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(NAV_TITLE_MEMORY_FULL, "Memory nearly full"),
	.hint = TRN(HINT_OK_CHOOSE_BACK_CANCELS, "OK choose  Back cancel"),
	.count = full_count, .item = full_item, .select = full_select, .body = full_body,
};

// --- Yes / no for what can't be undone (P7: No first). It stands in place of the menu or a waypoint's page (over the
// list of courses for a course, over Memory for its deletes), so an answer goes back to the pages, the list or
// Memory ---

static uint16_t confirm_count(void) { return 2; }

static void confirm_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t yes[] = { TRN(NAV_ROW_YES_CLEAR, "Yes, clear"), TRN(NAV_ROW_YES_RESET, "Yes, reset"),
		TRN(NAV_ROW_YES_DELETE, "Yes, delete") };
	uint16_t kind = ui_frame()->arg;
	if (i == 0) {
		str_copy(it->label, sizeof it->label, TR(NAV_ROW_NO_KEEP, "No, keep it"));
	} else {
		kind = kind == CONFIRM_CLEAR || kind == CONFIRM_TRIP ? kind : CONFIRM_DELETE;
		str_copy(it->label, sizeof it->label, tr(yes[kind]));
		it->flags |= UI_ITEM_WARN;
	}
}

static void confirm_select(uint16_t i, bool hold)
{
	(void)hold;
	uint16_t kind = ui_frame()->arg;
	ui_pop();
	if (i == 0)
		return;
	switch (kind) {
	case CONFIRM_CLEAR:
		ui_svc_nav_track_clear();
		ui_toast(TR(NAV_TOAST_TRACK_CLEARED, "Track cleared"));
		break;
	case CONFIRM_TRIP:
		ui_svc_nav_trip_reset();
		ui_toast(TR(NAV_TOAST_TRIP_RESET, "Trip reset"));
		break;
	case CONFIRM_COURSE:
		if (ui_svc_nav_course_delete(confirm_number))
			ui_toast(TR(NAV_TOAST_COURSE_DELETED, "Course deleted"));
		break;
	case CONFIRM_WPTS:
		if (ui_svc_nav_wpt_clear())
			ui_toast(TR(NAV_TOAST_WAYPOINTS_DELETED, "Waypoints deleted"));
		break;
	case CONFIRM_COURSES:
		if (ui_svc_nav_course_clear())
			ui_toast(TR(NAV_TOAST_COURSES_DELETED, "Courses deleted"));
		break;
	case CONFIRM_TRACK:
		ui_svc_nav_track_clear();
		ui_toast(TR(NAV_TOAST_TRACK_DELETED, "Track deleted"));
		break;
	case CONFIRM_ALL:
		(void)ui_svc_nav_wpt_clear();
		ui_svc_nav_track_clear();
		ui_svc_nav_aprs_clear();
		ui_toast(TR(NAV_TOAST_ALL_DELETED, "All deleted"));
		break;
	case CONFIRM_APRS:
		ui_svc_nav_aprs_clear();
		ui_toast(TR(NAV_TOAST_APRS_DELETED, "APRS tracks deleted"));
		break;
	default:
		if (ui_svc_nav_wpt_delete(confirm_number))
			ui_toast(TR(NAV_TOAST_DELETED, "Waypoint deleted"));
		break;
	}
}

static const char *confirm_body(void)
{
	char *t = nav_body;
	sbuf_t b;
	sb_init(&b, t, sizeof nav_body);
	switch (ui_frame()->arg) {
	case CONFIRM_CLEAR:
		return TR(NAV_ASK_CLEAR_TRACK, "Clear the track log? The waypoints stay.");
	case CONFIRM_TRIP:
		return TR(NAV_ASK_RESET_TRIP, "Reset the trip computer to zero?");
	case CONFIRM_COURSE:
		// the course open (Delete is on its page)
		sb_str(&b, TR(NAV_ASK_DELETE_COURSE, "Delete course "));
		sb_str(&b, cs_ok && cs.number == confirm_number ? cs.name : "");
		sb_str(&b, TR(NAV_ASK_DELETE_COURSE_END, "? Its waypoints stay."));
		return t;
	case CONFIRM_WPTS:
		return TR(NAV_ASK_DELETE_WAYPOINTS, "Delete every waypoint? The courses go too.");
	case CONFIRM_COURSES:
		return TR(NAV_ASK_DELETE_COURSES, "Delete every course? The waypoints stay.");
	case CONFIRM_TRACK:
		return TR(NAV_ASK_DELETE_TRACK, "Delete the track log? The waypoints stay.");
	case CONFIRM_ALL:
		return TR(NAV_ASK_DELETE_ALL, "Delete every waypoint and course, the whole track and the APRS tracks?");
	case CONFIRM_APRS:
		return TR(NAV_ASK_DELETE_APRS, "Delete the other stations' APRS tracks? Your own track stays.");
	default: {
		nav_wpt_t w;
		sb_str(&b, TR(NAV_ASK_DELETE, "Delete waypoint "));
		if (ui_svc_nav_wpt_find(confirm_number, &w))
			sb_str(&b, w.name);
		else
			sb_u32(&b, confirm_number, 3);
		sb_chr(&b, '?');
		return t;
	}
	}
}

const ui_scr_def_t ui_nav_confirm_screen = {
	.name = "nav-confirm", .flags = SF_LIST, .prefix = TRN(NAV_TITLE_NAVIGATION, "Navigation"),
	.hint = TRN(HINT_OK_CHOOSE_BACK_CANCELS, "OK choose  Back cancel"),
	.count = confirm_count, .item = confirm_item, .select = confirm_select, .body = confirm_body,
};
#endif
