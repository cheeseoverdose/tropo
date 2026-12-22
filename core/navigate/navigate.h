// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// Basic eTrex-style navigation (docs/spec/navigate.md): a track log, waypoints, courses, a go-to target (a waypoint, a
// point, a course followed point by point, or TracBack back along the track) and a trip computer, kept in the board's
// navigation area of the data flash (hal_flash_map_t.navigate_*).
//
// Two sides. The housekeeping task feeds GPS fixes (navigate_fix) and runs what the UI asked for (navigate_poll):
// every flash write and erase happens there. Other tasks (the UI) read a copy of the state (navigate_view), read
// waypoints and track points from the flash (the storage lock serializes them with the writes) and queue requests,
// which never wait for the flash. Built with CONFIG_NAVIGATE.
#ifndef NAVIGATE_H
#define NAVIGATE_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"

#define NAV_NAME_LEN		10	// a waypoint's name, characters
#define NAV_WPT_MAX		500	// waypoints kept
#define NAV_NUMBER_MAX		999	// automatic names run 001 .. 999
#define NAV_ALT_NONE		INT16_MIN
#define NAV_SPEED_NONE		0xFFFFu
#define NAV_COURSE_NONE		0xFFFFu
#define NAV_ZOOM_COUNT		12	// the map's scales (ui_navigate.c has the meters)
#define NAV_ZOOM_DEFAULT	4
#define NAV_ZOOM_AUTO		NAV_ZOOM_COUNT	// nav_view_t.zoom: the map picks the scale that shows the target
#define NAV_FIX_STALE_MS	5000u	// the last fix counts this long
#define NAV_COURSE_MAX		40	// courses kept
#define NAV_COURSE_POINTS	50	// waypoints a course
#define NAV_COURSE_NUMBER_MAX	99
#define NAV_UTC_NONE		INT8_MAX	// nav_settings_t.utc_q: not set
#define NAV_REST_UNKNOWN	UINT32_MAX	// nav_target_t.rest_m: not known yet (TracBack measures it a pass at a time)
#define NAV_LOG_M_MIN		5u		// nav_settings_t.log_m: the closest the track log's points may be, meters,
#define NAV_LOG_M_MAX		50u		// the farthest (a long trip in the same memory),
#define NAV_LOG_M_STEP		5u		// the step between them,
#define NAV_LOG_M_DEFAULT	15u		// and the spacing until one is set
#define NAV_PAN_MIN		1u		// nav_settings_t.pan: the map's panning speeds (7 slower, 9 faster),
#define NAV_PAN_MAX		10u
#define NAV_PAN_DEFAULT		4u		// half the scale bar a press

// One GPS fix
typedef struct {
	int32_t lat, lon;	// 1e-7 degree
	int16_t alt_m;		// NAV_ALT_NONE: unknown
	uint16_t speed_kmh;	// NAV_SPEED_NONE: unknown
	uint16_t course;	// 0..359; NAV_COURSE_NONE: unknown or standing still
	uint32_t time;		// seconds since 2000-01-01 00:00 UTC, 0 unknown
	uint16_t hdop10;	// horizontal dilution of precision x 10; 0 unknown
	uint8_t sats;		// satellites used; 0 unknown
	uint8_t mode;		// 2 a 2D fix, 3 a 3D fix; 0 unknown
} nav_fix_t;

typedef struct {
	uint16_t number;	// 1..NAV_NUMBER_MAX: the waypoint's identity
	char name[NAV_NAME_LEN + 1];
	int32_t lat, lon;
	int16_t alt_m;
	uint32_t time;		// when it was marked, as nav_fix_t.time
	uint16_t slot;		// where it is stored now (navigate_wpt_at), as a read found it
	uint8_t symbol;		// NAV_SYM_*: what it marks
} nav_wpt_t;

// Waypoint symbols: a plain waypoint is the only one this firmware makes. The byte is stored and copied as it is, so
// a waypoint that came with another symbol (1 and 2 in the firmware this one grew from) keeps it; the map draws every
// waypoint the same
enum { NAV_SYM_NONE };

typedef struct {
	int32_t lat, lon;
	int16_t alt_m;
	uint32_t time;
	bool seg_start;		// the first point after a gap: no line joins it to the point before
} nav_point_t;

// A course: waypoints to go to in turn (eTrex routes): their numbers, so a rename shows and a deleted one is left out
typedef struct {
	uint16_t number;	// 1..NAV_COURSE_NUMBER_MAX: the course's identity
	char name[NAV_NAME_LEN + 1];
	uint8_t count;
	uint16_t points[NAV_COURSE_POINTS];	// waypoint numbers, start to end
	uint16_t slot;		// where a read found it
} nav_course_t;

// A course as a list shows it (navigate_course_each)
typedef struct {
	uint16_t number;
	char name[NAV_NAME_LEN + 1];
	uint8_t count;
	uint16_t slot;
} nav_course_brief_t;

typedef struct {
	uint32_t odo_m;		// distance moved
	uint32_t moving_s, stopped_s;	// with a fix, moving (1 km/h or more) or not
	uint16_t max_kmh;
	int16_t alt_max, alt_min;	// NAV_ALT_NONE until a fix has a height
	uint32_t ascent_m, descent_m;	// climbed and come down: GPS heights, smoothed, counted in steps of 10 m
} nav_trip_t;

enum { NAV_TARGET_NONE, NAV_TARGET_WPT, NAV_TARGET_POINT, NAV_TARGET_COURSE, NAV_TARGET_TRACBACK };
typedef struct {
	uint8_t kind;		// NAV_TARGET_*
	uint16_t number;	// WPT: the waypoint; COURSE: the course
	char name[NAV_NAME_LEN + 1];	// the point gone to now
	int32_t lat, lon;	// ... where it is
	int16_t alt_m;		// ... its height (NAV_ALT_NONE)
	// COURSE and TRACBACK: the point gone to now moves on as each is reached
	char course[NAV_NAME_LEN + 1];	// COURSE: its name
	bool reverse;		// COURSE: followed from its end to its start
	bool done;		// the last point is reached
	uint8_t leg, legs;	// COURSE: the point gone to now (0 .. legs - 1) of the course's points that exist
	uint32_t rest_m;	// the way on from the point gone to now to the end, along the course or the track
				// (NAV_REST_UNKNOWN while TracBack measures it)
	uint32_t tb_seq;	// TRACBACK: the track point gone to now: its sector's sequence ...
	uint16_t tb_idx;	// ... and its slot
} nav_target_t;

typedef struct {
	bool magnetic;		// bearings and headings shown from magnetic north
	int8_t variation;	// magnetic: degrees east of true north (west negative)
	int8_t utc_q;		// local time's offset from UTC in quarter hours (sunrise, sunset); NAV_UTC_NONE: not set
	bool track_up;		// the map turns with the course
	uint8_t log_m;		// the track log's spacing: a point once this many meters from the last (NAV_LOG_M_*)
	uint8_t pan;		// the map's panning speed, NAV_PAN_MIN to NAV_PAN_MAX (how far 2 4 6 8 move it)
	bool aprs;		// other stations heard on APRS: logged, on the map and on their page
	bool aprs_simplex;	// APRS heard: only the positions heard direct shown (else through digipeaters too)
	uint8_t aprs_range;	// APRS range: stations shown this many NAV_APRS_RANGE_STEP_M from the radio at most
	bool aprs_old;		// Old APRS tracks: every position logged shown, not only NAV_APRS_SHOW_S of them
	bool topo_hidden;	// the contour lines left off the map
	bool names_hidden;	// the basemap's names (towns, peaks, huts) left off the map
} nav_settings_t;

#define NAV_APRS_RANGE_STEP_M	10000u	// nav_settings_t.aprs_range, in tens of km: 10 to 100 km in steps of 10,
#define NAV_APRS_RANGE_MAX	25u	// then 150, 200 and 250 km (ui_navigate.c steps it so),
#define NAV_APRS_RANGE_DEFAULT	1u	// 10 km until one is set

// Other stations heard on APRS (docs/spec/navigate.md 2.5): their positions logged in the area's last sectors, apart
// from the track, kept as the track is (the oldest written over when full); the map shows NAV_APRS_SHOW_S of them
#define NAV_APRS_CALL_LEN	9u		// with the SSID: "ZL1ABC-12"
#define NAV_APRS_SHOW_S		(24u * 3600u)
typedef struct {
	int32_t lat, lon;
	uint32_t time;		// when it was heard, as nav_fix_t.time
	uint16_t course;	// the course it sent, 0-358 in steps of 2; NAV_COURSE_NONE when it sent none
	bool direct;		// heard without a digipeater
	char call[NAV_APRS_CALL_LEN + 1];
} nav_aprs_pt_t;

// Why a request failed
enum { NAV_OK, NAV_ERR_NO_FIX, NAV_ERR_FULL, NAV_ERR_BUSY, NAV_ERR_STORE, NAV_ERR_NOT_FOUND, NAV_ERR_OFF,
	NAV_ERR_COURSES_FULL };

typedef struct {
	bool ready;		// the flash area is there and usable
	bool log_on;		// the track log records (Record tracks: on at every start)
	bool gps_lock;		// the GPS lock is one the track log trusts: it records only then (navigate_fix)
	bool fix;		// pos is a fix under NAV_FIX_STALE_MS old
	nav_fix_t pos;
	uint32_t fix_ms;	// when pos came (hal_millis)
	bool moving;		// the last fix's speed is 1 km/h or more
	nav_target_t target;
	nav_trip_t trip;
	uint16_t wpt_count;
	uint32_t points;	// track points since the track was last cleared
	uint32_t capacity;	// track points the area holds
	uint32_t aprs_points;	// other stations' positions logged since the last clear (2.5)
	uint32_t aprs_capacity;	// and how many the log holds (0: no room for it in this area)
	uint8_t zoom;		// the map's scale, 0 .. NAV_ZOOM_COUNT - 1, or NAV_ZOOM_AUTO
	nav_settings_t set;
	uint8_t course_count;
	uint32_t leg_serial;	// moves when a course or TracBack reaches its point gone to (or its end)
	uint32_t serial;	// moves when anything a screen shows changes
	uint8_t last_error;	// NAV_ERR_* of the newest request that failed
	uint32_t error_serial;	// moves with each failure
	uint16_t marked;	// the number the newest Mark wrote (0: none yet)
	uint32_t marked_serial;	// moves when a Mark is written
} nav_view_t;

#if CONFIG_NAV_NZ
#include "navigate/nav_nz.h"
#endif
// The clock's offset from UTC at a time (as nav_fix_t.time), in quarter hours: the time zone set
// (nav_settings_t.utc_q). With none set it is New Zealand's own clock in a CONFIG_NAV_NZ build, daylight saving and
// all, and NAV_UTC_NONE in any other: no clock, so times of the day are told from now
static inline int8_t nav_zone_q(int8_t utc_q, uint32_t t)
{
#if CONFIG_NAV_NZ
	if (utc_q == NAV_UTC_NONE)
		return nav_nz_utc_q(t);
#else
	(void)t;
#endif
	return utc_q;
}

// The short copy lock (another task reads while the housekeeping task writes); NULL for none (host tests)
void navigate_set_lock(void (*lock)(void), void (*unlock)(void));
// Start-up, after storage_init: find the area and what it holds; formats it the first time. False: no area
bool navigate_init(uint32_t now_ms);
// Housekeeping task, about once a second: a new GPS fix (NULL: none now). Logs the track and runs the trip computer
void navigate_fix(const nav_fix_t *f, uint32_t now_ms);
// Housekeeping task, every pass: the requests the UI queued, and the state saves that are due
void navigate_poll(uint32_t now_ms);
// Power off: save the state now
void navigate_flush(uint32_t now_ms);

void navigate_view(nav_view_t *out);

// --- Requests (any task; they run in navigate_poll) ---
// Mark the current position as a new waypoint, named after its number when name is NULL or empty. Returns the number
// it gets, 0 with no fix, no area or the waypoints full (the view's last_error says which)
uint16_t navigate_mark(const char *name);
// The same at a point (the map's crosshair); needs no fix
uint16_t navigate_mark_at(int32_t lat, int32_t lon, const char *name);
// A waypoint with a symbol (NAV_SYM_*): here (the fix) or at lat, lon
uint16_t navigate_mark_sym(bool here, int32_t lat, int32_t lon, const char *name, uint8_t symbol);
// A waypoint goes, out of every course too
bool navigate_wpt_delete(uint16_t number);
// Every waypoint goes, and every course with them (a course is a list of them); every course alone. Queued for the
// housekeeping task (it erases their sectors): false without the area or while the same request waits
bool navigate_wpt_clear(void);
bool navigate_course_clear(void);
// A position another station sent, heard on APRS direct or through digipeaters: the APRS receiver's hook, any task.
// Logged with the setting on, a clock (a fix since start-up) and the station no farther from the radio's last fix than
// the most APRS range can be (100 km); queued for the housekeeping task
// course: as APRS sends it, 1-360 (360 north), else NAV_COURSE_NONE
void navigate_aprs_heard(const char *call, int32_t lat, int32_t lon, uint16_t course, bool direct, uint32_t now_ms);
// The positions logged, newest first, back to back_s before now (0: all of them; none without a clock), until fn
// returns false
uint32_t navigate_aprs_each(uint32_t now_ms, uint32_t back_s, bool (*fn)(const nav_aprs_pt_t *p, void *ctx), void *ctx);
// Every position logged goes: the log starts after the newest, as a cleared track does
void navigate_aprs_clear(void);
// Room when nearly full (the Memory alert): the oldest quarter of the track (whole sectors, at least one, never the
// one being filled), or the NAV_TRIM_WPTS oldest waypoints (by when they were marked; out of their courses too).
// Queued as the clears are
#define NAV_TRIM_WPTS		50u
bool navigate_track_trim(void);
bool navigate_wpt_trim(void);
bool navigate_aprs_trim(void);	// the APRS log's oldest quarter, as the track's
#if CONFIG_NAV_FORGET
// The track's points from a time up to another (as nav_fix_t.time; the second not included) go: a day of it, where
// a copy of the track deleted that day. Their slots are marked deleted and written over with zeros, so the rest of
// the track stays where it is; the oldest sectors left without a point are given back as a trim gives them, and a
// track left without any is cleared. Queued for the housekeeping task, which goes through the track a few
// sectors a pass: false without the area, for a span of nothing (to at or before from), or while NAV_FORGET_MAX wait
#define NAV_FORGET_MAX		4u
bool navigate_track_forget(uint32_t from, uint32_t to);
// How those stand: the ones waiting or running, and how many have finished since start-up (it wraps)
void navigate_track_forgets(uint8_t *waiting, uint16_t *done);
#endif
bool navigate_wpt_rename(uint16_t number, const char *name);
bool navigate_goto_wpt(uint16_t number);
void navigate_goto_point(int32_t lat, int32_t lon, const char *name);
void navigate_stop(void);
void navigate_track_clear(void);
void navigate_trip_reset(void);
void navigate_set_log(bool on);	// the track log records (on at every start; not saved)
void navigate_set_zoom(uint8_t zoom);
void navigate_set_settings(const nav_settings_t *s);
// Follow a course, point by point, from its start (or its end, reverse); false when it has no waypoint left
bool navigate_goto_course(uint16_t number, bool reverse);
// Back along the track, point by point, to its oldest; false with no fix or no track
bool navigate_tracback(void);
// Write a course (number 0: a new one, which gets the next free number). Returns its number; 0 busy, full or no area
uint16_t navigate_course_save(const nav_course_t *c);
bool navigate_course_delete(uint16_t number);

// --- Reading (any task; reads the flash) ---
bool navigate_wpt_find(uint16_t number, nav_wpt_t *out);
// The waypoint in a slot a read gave (a list keeps slots, not names); false when it isn't one now
bool navigate_wpt_at(uint16_t slot, nav_wpt_t *out);
// Every waypoint, in no particular order, until fn returns false. Returns how many it gave
uint16_t navigate_wpt_each(bool (*fn)(const nav_wpt_t *w, void *ctx), void *ctx);
// Track points, newest first, at most max, until fn returns false. Returns how many it gave. A point whose slot
// before it holds none (deleted: navigate_track_forget) comes as a segment's first: no line crosses what was deleted
uint32_t navigate_track_each(uint32_t max, bool (*fn)(const nav_point_t *p, void *ctx), void *ctx);
// The oldest point of the track (Back to start); false when the track is empty
bool navigate_track_oldest(nav_point_t *out);
// A track point's place in the log: its sector's sequence and its slot there. A point logged later has a later place,
// also after a clear or a trim, so a copy of the track asks for the points after the last place it has
typedef struct {
	uint32_t seq;
	uint16_t idx;
} nav_track_at_t;
// The places of the track's oldest and newest points; false when the track is empty
bool navigate_track_ends(nav_track_at_t *oldest, nav_track_at_t *newest);
// Track points after a place, oldest first, at most max, until fn returns false. From the oldest point when the place
// is NULL or not one the track holds (the points after it trimmed, cleared or come round over, or a place it never
// had): *from_oldest says so. *end gets the place of the last slot it passed, a point or a deleted one (left as it
// was when it passed none), so a copy that asks after it next never goes over deleted slots again. Returns how many
// it gave
uint32_t navigate_track_after(const nav_track_at_t *after, uint32_t max, bool *from_oldest, nav_track_at_t *end,
			      bool (*fn)(const nav_point_t *p, const nav_track_at_t *at, void *ctx), void *ctx);
bool navigate_course_find(uint16_t number, nav_course_t *out);
// The course in a slot a read gave; false when it isn't one now
bool navigate_course_at(uint16_t slot, nav_course_t *out);
// The same without its points (a list's row)
bool navigate_course_brief_at(uint16_t slot, nav_course_brief_t *out);
// Every course, in no particular order, until fn returns false. Returns how many it gave
uint8_t navigate_course_each(bool (*fn)(const nav_course_brief_t *c, void *ctx), void *ctx);
// The course followed now: its points that exist, in the order they are gone to, until fn returns false (none when
// not following one). Returns how many it gave
uint8_t navigate_route_each(bool (*fn)(int32_t lat, int32_t lon, int16_t alt, void *ctx), void *ctx);

// The firmware's glue (navigate_glue.c): the board GPS from the position service into navigate_fix, then
// navigate_poll. The housekeeping loop calls it every pass
void navigate_glue_poll(uint32_t now_ms);

#endif
