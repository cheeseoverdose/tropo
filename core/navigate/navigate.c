// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// Basic eTrex-style navigation (navigate.h, docs/spec/navigate.md 2-5).
//
// The area (hal_flash_map_t.navigate_*), in 4 KB sectors:
//   0      the area header: magic, layout version, size, CRC. Missing or wrong: the area is formatted (the first run)
//   1      the state log: 64-byte records appended (settings, target, trip computer, where the track starts); the
//          newest with a good CRC counts. Full: erased and started again
//   2-5    waypoints: 512 slots of 32 bytes. A slot is empty (all 0xFF), used (0xA5) or deleted (0x00): a delete
//          programs one byte, and a sector full of deleted slots is rewritten through the storage journal
//   6-7    courses: 64 slots of 128 bytes, kept as the waypoints are (a change writes a new slot and deletes the old)
//   8-     the track ring: each sector a 16-byte header (magic, sequence number) and 255 points of 16 bytes. The
//          newest sector has the highest sequence; the oldest is erased when the ring comes round to it
//
// A point or a waypoint is programmed with its commit byte last, so a power cut leaves either nothing or a slot that
// reads as not written; readers skip anything whose check doesn't match. A track point deleted by its time
// (navigate_track_forget, with CONFIG_NAV_FORGET) has its flags byte written to zero, which no point has, and then its
// slot written over with zeros; a sector left without a point gets a zero in its header (TRK_GONE_AT), and readers
// pass it by without reading its slots. The readers know both in every build: the track may come from one with it.
#include <string.h>
#include "board.h"
#include "storage/storage.h"
#include "navigate/navigate.h"
#include "navigate/nav_geo.h"

#if CONFIG_NAVIGATE

#define SECTOR			STORAGE_SECTOR
#define S_HEADER		0u
#define S_STATE			1u
#define S_WPT			2u
#define WPT_SECTORS		4u
#define S_COURSE		6u
#define COURSE_SECTORS		2u
#define S_TRACK			8u
#define MIN_TRACK_SECTORS	4u

#define AREA_MAGIC		0x31564E54u	// "TNV1"
#define AREA_VERSION		1u
#define TRK_MAGIC		0x4B525454u	// "TTRK"
#define STATE_MAGIC		0x32534E54u	// "TNS2": the 128-byte record (the first build's 64-byte "TNST" ones are skipped)

#define PT_SIZE			16u
#define PT_HDR			16u
#define PTS_PER_SECTOR		((SECTOR - PT_HDR) / PT_SIZE)
#define TRK_GONE_AT		12u		// a track sector's header: 0x00 here once every point in it was deleted
#define FORGET_SECTORS		8u		// a delete by time goes through this many sectors a pass (it ends after one it wrote in)
// The APRS log (2.5): the area's last sectors, an eighth of what the track would have, up to 32; none under 2
#define APRS_MAGIC		0x52504154u	// "TAPR"
#define AP_SIZE			24u
#define AP_HDR			16u
#define APS_PER_SECTOR		((SECTOR - AP_HDR) / AP_SIZE)
#define APRS_SECTORS_MAX	32u
#define APRS_Q			2u	// positions waiting for the housekeeping task
#define AP_DIRECT		0x7Eu	// a position's mark: heard direct ...
#define AP_DIGI			0x7Du	// ... or through a digipeater
#define PT_WRITTEN		0x7Eu		// a point's flags byte: this (an erased slot reads 0xFF, a deleted one 0x00),
#define PT_SEG			0x01u		// with this on a segment's first point
#define PT_FLAGS_AT		14u

#define WPT_SIZE		32u
#define WPTS_PER_SECTOR		(SECTOR / WPT_SIZE)
#define WPT_SLOTS		(WPT_SECTORS * WPTS_PER_SECTOR)
#define W_EMPTY			0xFFu
#define W_USED			0xA5u
#define W_DELETED		0x00u

#define STATE_SIZE		128u

#define COURSE_SIZE		128u
#define COURSES_PER_SECTOR	(SECTOR / COURSE_SIZE)
#define COURSE_SLOTS		(COURSE_SECTORS * COURSES_PER_SECTOR)
#define STATES_PER_SECTOR	(SECTOR / STATE_SIZE)

#define LOG_MIN_MS		2000u		// a track point at least this long after the last one (and the spacing set from it)
#define GAP_MS			60000u		// no fix this long: the next point starts a new segment
// The track log records only on a GPS lock it can trust, as a fix just after a cold start can sit tens of meters out
// and settles over seconds: LOCK_GOOD_MS of good fixes running (3D, LOCK_SATS satellites or more, HDOP LOCK_HDOP10 / 10
// or less), or LOCK_FAIR_MS of 3D fixes running whatever their HDOP (in the bush the numbers may never get good). A
// quality the receiver doesn't give counts as good. Kept until the fix goes stale (NAV_FIX_STALE_MS)
#define LOCK_GOOD_MS		10000u
#define LOCK_FAIR_MS		60000u
#define LOCK_SATS		5u
#define LOCK_HDOP10		25u
#define ODO_STEP_M		10u		// standing still, the odometer moves only in steps this long (GPS wander)
#define ODO_STEP_MOVING_M	3u
#define TRIP_DT_MAX_MS		5000u		// longer between fixes counts as this much
#define SAVE_SOON_MS		2000u		// a setting or the target changed: saved this long after
#define SAVE_TRIP_MS		600000u		// the trip computer: saved this often while it changes
#define CLIMB_STEP_M		10		// ascent and descent count in steps of this (GPS heights wander)
#define COURSE_ARRIVE_M		40u		// a course point is reached this close ...
#define COURSE_PASS_M		120u		// ... or passed this close, once the next one is nearer than it is to it
#define TB_ARRIVE_M		30u		// TracBack: a track point is reached this close
#define TB_STEP_M		60u		// TracBack's next point back is at least this far on
#define TB_MEASURE_PTS		2048u		// TracBack measures the way back this many points a pass

static void nolock(void) { }
static void (*lock_fn)(void) = nolock;
static void (*unlock_fn)(void) = nolock;
#define LOCK()		lock_fn()
#define UNLOCK()	unlock_fn()

// The store: written by the housekeeping task only, read by others under LOCK (the track position) or straight from
// the flash
static struct {
	bool ready;
	bool failed;		// a write or erase failed: nothing more is written until a restart
	uint32_t base;		// the area's first byte
	uint32_t trk_sectors;
	bool have_cur;		// a track sector has a header (none since the area was formatted: false)
	uint32_t cur, cur_seq, cur_idx;	// the track sector written now, its sequence, its used slots
	uint32_t start_seq;	// the track starts at the sector with this sequence (a clear moves it on)
	uint32_t points;
	uint32_t state_slot, state_seq;
	uint16_t wpt_count;
	uint16_t next_number;
	uint8_t course_count;
	uint16_t next_course;	// a new course's number (0: all taken)
	// the APRS log, as the track: the sector written now, its sequence and used slots, where the log starts
	uint32_t aprs_sectors;
	bool a_have_cur;
	uint32_t a_cur, a_cur_seq, a_cur_idx, a_start_seq, a_points;
} st;

// The course followed now: its waypoints that exist, in the order they are gone to (route_n under LOCK)
typedef struct {
	int32_t lat, lon;
	int16_t alt;
	uint16_t number;	// the waypoint
} route_pt_t;
static route_pt_t route[NAV_COURSE_POINTS];
static uint8_t route_n;

// The navigation state (LOCK for any field another task reads)
static struct {
	bool log_on;
	uint8_t zoom;
	nav_target_t target;
	nav_trip_t trip;
	bool have_fix;
	nav_fix_t pos;
	uint32_t fix_ms;
	bool moving;
	// the lock the track logger waits for: runs of good and of 3D fixes, from when
	bool gps_lock, good_run, fair_run;
	uint32_t good_ms, fair_ms;
	// the track logger: the last point it wrote
	bool logged_any, gap;
	int32_t log_lat, log_lon;
	uint32_t log_ms;
	// the trip computer
	bool anchor;
	int32_t a_lat, a_lon;
	uint32_t trip_ms, ms_acc;
	// requests (navigate_poll)
	bool req_mark;
	nav_wpt_t mark;
	uint16_t req_delete;
	uint16_t req_rename;
	char rename[NAV_NAME_LEN + 1];
	bool req_clear, req_trip_reset;
	bool req_wpt_clear, req_course_clear;	// every waypoint (and course), every course
	bool req_track_trim, req_wpt_trim;	// the oldest quarter of the track, the oldest waypoints
	bool req_aprs_clear, req_aprs_trim;
#if CONFIG_NAV_FORGET
	// the track's points of a time span deleted (navigate_track_forget): the spans waiting, the first one's pass
	// over the track once it runs (the sector it is at, whether every sector before held no point, and the first
	// sector that might), and how many are finished
	struct {
		uint32_t from, to;
	} fg_q[NAV_FORGET_MAX];
	uint8_t fg_n;
	bool fg_run, fg_lead;
	uint32_t fg_seq, fg_keep;
	uint16_t fg_done;
#endif
	nav_aprs_pt_t aprs_q[APRS_Q];		// other stations' positions heard, for the log
	uint8_t aprs_qn;
	bool clock_ok;				// a fix with its time since start-up: clock_t at clock_ms
	uint32_t clock_t, clock_ms;
	bool req_course;		// write course_req
	nav_course_t course_req;
	uint16_t req_course_delete;
	uint16_t req_goto_course;
	bool goto_reverse;
	bool req_tracback;
	bool route_rebuild;		// the course followed (or a waypoint of it) changed, or a restart: build route[] again
	bool leg_name;			// the course point gone to moved on: its waypoint's name
	// TracBack's way back, measured a pass at a time: from where it stopped (m_seq, m_idx) to the track's oldest
	bool tb_measuring;
	uint32_t m_seq, m_idx, m_sum, tb_stepped;
	int32_t m_lat, m_lon;
	// settings
	nav_settings_t set;
	// ascent and descent: the smoothed height (16ths of a meter) and where the last step was counted from
	bool alt_have;
	int32_t alt_f16, alt_ref;
	uint32_t leg_serial;		// moves when a course or TracBack point is reached
	// saving: a change marks state_dirty; the poll notes when it saw it (dirty_seen) and saves SAVE_SOON_MS later
	bool state_dirty, dirty_seen, trip_dirty;
	uint32_t dirty_ms, trip_saved_ms;
	// for the screens
	uint32_t serial;
	uint8_t last_error;
	uint32_t error_serial;
	uint16_t marked;
	uint32_t marked_serial;
} nv;

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool blank(const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (p[i] != 0xFFu)
			return false;
	}
	return true;
}

// The flash, one operation at a time under the storage lock (the CPS and the settings share the chip)
static bool f_read(uint32_t a, void *b, uint32_t n)
{
	storage_lock();
	bool ok = board.flash->read(a, b, n);
	storage_unlock();
	return ok;
}

static bool fail_store(void)
{
	st.failed = true;
	return false;
}

static bool f_write(uint32_t a, const void *b, uint32_t n)
{
	storage_lock();
	bool ok = board.flash->write(a, b, n);
	storage_unlock();
	return ok || fail_store();
}

static bool f_erase(uint32_t a)
{
	storage_lock();
	bool ok = board.flash->erase(a);
	storage_unlock();
	return ok || fail_store();
}

static uint32_t sec_addr(uint32_t s) { return st.base + s * SECTOR; }
static uint32_t trk_addr(uint32_t i) { return sec_addr(S_TRACK + i); }
static uint32_t ap_addr(uint32_t i) { return sec_addr(S_TRACK + st.trk_sectors + i); }
static uint32_t wpt_addr(uint32_t slot) { return sec_addr(S_WPT) + slot * WPT_SIZE; }

static void set_error(uint8_t e)
{
	nv.last_error = e;
	nv.error_serial++;
	nv.serial++;
}

static void name_copy(char *dst, const char *src)
{
	size_t n = 0;
	if (src != NULL) {
		while (n < NAV_NAME_LEN && src[n] != '\0') {
			dst[n] = src[n];
			n++;
		}
	}
	memset(dst + n, 0, NAV_NAME_LEN + 1 - n);
}

static void number_name(char *dst, uint16_t number)
{
	dst[0] = (char)('0' + number / 100u % 10u);
	dst[1] = (char)('0' + number / 10u % 10u);
	dst[2] = (char)('0' + number % 10u);
	memset(dst + 3, 0, NAV_NAME_LEN + 1 - 3);
}

// --- Track points ---

static uint8_t pt_check(const uint8_t *p)
{
	uint8_t s = 0x5Au;
	for (int i = 0; i < 15; i++)
		s = (uint8_t)(s + p[i]);
	return s;
}

static void pt_encode(uint8_t *p, const nav_point_t *pt)
{
	put32(&p[0], (uint32_t)pt->lat);
	put32(&p[4], (uint32_t)pt->lon);
	put32(&p[8], pt->time);
	put16(&p[12], (uint16_t)pt->alt_m);
	p[14] = (uint8_t)(PT_WRITTEN | (pt->seg_start ? PT_SEG : 0u));
	p[15] = pt_check(p);
}

static bool pt_decode(const uint8_t *p, nav_point_t *pt)
{
	if ((p[PT_FLAGS_AT] & (uint8_t)~PT_SEG) != PT_WRITTEN || p[15] != pt_check(p))
		return false;
	pt->lat = (int32_t)get32(&p[0]);
	pt->lon = (int32_t)get32(&p[4]);
	pt->time = get32(&p[8]);
	pt->alt_m = (int16_t)get16(&p[12]);
	pt->seg_start = (p[14] & PT_SEG) != 0;
	return true;
}

// A ring sector's header (the track's or the APRS log's): true with its sequence when it is one, and whether it is
// marked as holding no point any more (gone; NULL: not asked)
static bool ring_header(uint32_t a, uint32_t magic, uint32_t *seq, bool *gone)
{
	uint8_t h[16];
	if (!f_read(a, h, sizeof h) || get32(&h[0]) != magic || get32(&h[8]) != ~get32(&h[4]))
		return false;
	*seq = get32(&h[4]);
	if (gone != NULL)
		*gone = h[TRK_GONE_AT] == 0x00u;
	return true;
}

static bool trk_header(uint32_t i, uint32_t *seq) { return ring_header(trk_addr(i), TRK_MAGIC, seq, NULL); }
// The same with its mark: every point in it deleted (navigate_track_forget), so a reader needn't read its slots
static bool trk_header_gone(uint32_t i, uint32_t *seq, bool *gone)
{
	return ring_header(trk_addr(i), TRK_MAGIC, seq, gone);
}

// The used slots of a ring sector (n of size bytes after its header): the written ones come first, so the first blank
// slot ends them
static uint32_t ring_used(uint32_t a, uint32_t size, uint32_t n)
{
	uint32_t lo = 0, hi = n;
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;
		uint8_t p[AP_SIZE];
		if (!f_read(a + 16u + mid * size, p, size))
			return mid;
		if (blank(p, size))
			hi = mid;
		else
			lo = mid + 1;
	}
	return lo;
}

static uint32_t trk_used(uint32_t i) { return ring_used(trk_addr(i), PT_SIZE, PTS_PER_SECTOR); }

static uint32_t trk_prev(uint32_t i)
{
	return i == 0 ? st.trk_sectors - 1 : i - 1;
}

// The points the ring always holds: every sector but the one being filled (just before the ring comes round it holds
// up to a sector more)
static uint32_t capacity(void)
{
	return (st.trk_sectors - 1u) * PTS_PER_SECTOR;
}

// Count the track's points: the current sector's, then each older one in sequence down to start_seq
static void trk_count(void)
{
	st.points = 0;
	if (!st.have_cur || st.cur_seq < st.start_seq)
		return;
	st.points = st.cur_idx;
	uint32_t i = st.cur, seq = st.cur_seq;
	for (uint32_t k = 1; k < st.trk_sectors; k++) {
		uint32_t s;
		i = trk_prev(i);
		if (seq == 0 || seq - 1u < st.start_seq || !trk_header(i, &s) || s != seq - 1u)
			break;
		seq = s;
		st.points += PTS_PER_SECTOR;
	}
}

// Append a point; opens (erases) the next sector of the ring when the current one is full
static bool trk_append(const nav_point_t *pt)
{
	if (!st.have_cur || st.cur_idx >= PTS_PER_SECTOR || st.cur_seq < st.start_seq) {
		uint32_t next = st.have_cur ? (st.cur + 1u) % st.trk_sectors : 0u;
		uint32_t seq = st.have_cur ? st.cur_seq + 1u : (st.start_seq != 0 ? st.start_seq : 1u);
		if (seq < st.start_seq)
			seq = st.start_seq;
		uint8_t h[PT_HDR];
		memset(h, 0xFF, sizeof h);
		put32(&h[0], TRK_MAGIC);
		put32(&h[4], seq);
		put32(&h[8], ~seq);
		if (!f_erase(trk_addr(next)) || !f_write(trk_addr(next), h, sizeof h))
			return false;
		LOCK();
		st.cur = next;
		st.cur_seq = seq;
		st.cur_idx = 0;
		st.have_cur = true;
		if (st.points > capacity())
			st.points = capacity();	// the ring came round onto the track's oldest sector: it went
		UNLOCK();
	}
	uint8_t p[PT_SIZE];
	pt_encode(p, pt);
	if (!f_write(trk_addr(st.cur) + PT_HDR + st.cur_idx * PT_SIZE, p, sizeof p))
		return false;
	LOCK();
	st.cur_idx++;
	st.points++;
	UNLOCK();
	return true;
}

uint32_t navigate_track_each(uint32_t max, bool (*fn)(const nav_point_t *p, void *ctx), void *ctx)
{
	LOCK();
	bool ok = st.ready && st.have_cur;
	uint32_t sec = st.cur, seq = st.cur_seq, used = st.cur_idx, start = st.start_seq;
	UNLOCK();
	if (!ok || seq < start || max == 0)
		return 0;
	uint32_t n = 0;
	uint8_t buf[16 * PT_SIZE];
	// A point is given once the slot before it (the next older) is read: one that holds no point, deleted
	// (navigate_track_forget) or torn by a power cut, makes it a segment's first, so no line crosses what went
	nav_point_t held;
	bool have = false, gone = false;	// gone: the sector's header says no point is left in it
	for (uint32_t k = 0; k < st.trk_sectors; k++) {
		uint32_t hi = gone ? 0u : used;
		if (gone && have) {
			held.seg_start = true;
			have = false;
			n++;
			if (!fn(&held, ctx) || n >= max)
				return n;
		}
		while (hi > 0) {
			uint32_t lo = hi > 16u ? hi - 16u : 0u;
			if (!f_read(trk_addr(sec) + PT_HDR + lo * PT_SIZE, buf, (hi - lo) * PT_SIZE))
				return n;
			for (uint32_t i = hi; i-- > lo;) {
				nav_point_t p;
				bool is = pt_decode(&buf[(i - lo) * PT_SIZE], &p);
				if (have) {
					if (!is)
						held.seg_start = true;
					have = false;
					n++;
					if (!fn(&held, ctx) || n >= max)
						return n;
				}
				if (is) {
					held = p;
					have = true;
				}
			}
			hi = lo;
		}
		uint32_t s;
		sec = trk_prev(sec);
		if (seq == 0 || seq - 1u < start || !trk_header_gone(sec, &s, &gone) || s != seq - 1u)
			break;
		seq = s;
		used = PTS_PER_SECTOR;
	}
	if (have) {	// the track's oldest point
		n++;
		(void)fn(&held, ctx);
	}
	return n;
}

// The track as a reader takes it: the sector being filled, its sequence and used slots, and the track's start
typedef struct {
	uint32_t sec, seq, used, start;
} trk_snap_t;

static bool trk_snap(trk_snap_t *s)
{
	LOCK();
	bool ok = st.ready && st.have_cur;
	s->sec = st.cur;
	s->seq = st.cur_seq;
	s->used = st.cur_idx;
	s->start = st.start_seq;
	UNLOCK();
	return ok && s->seq >= s->start;
}

// Back through the headers from the sector being filled to the track's oldest sector: its ring index and sequence
static void trk_oldest_sec(const trk_snap_t *t, uint32_t *sec, uint32_t *seq)
{
	*sec = t->sec;
	*seq = t->seq;
	for (uint32_t k = 1; k < st.trk_sectors; k++) {
		uint32_t s, prev = trk_prev(*sec);
		if (*seq == 0 || *seq - 1u < t->start || !trk_header(prev, &s) || s != *seq - 1u)
			break;
		*sec = prev;
		*seq = s;
	}
}

bool navigate_track_oldest(nav_point_t *out)
{
	trk_snap_t t;
	if (!trk_snap(&t))
		return false;
	// The oldest sector of the track, then its first good point
	uint32_t sec, seq;
	trk_oldest_sec(&t, &sec, &seq);
	for (uint32_t tries = 0; tries < st.trk_sectors; tries++) {
		uint8_t buf[16 * PT_SIZE];
		for (uint32_t lo = 0; lo < PTS_PER_SECTOR; lo += 16u) {
			uint32_t n = PTS_PER_SECTOR - lo < 16u ? PTS_PER_SECTOR - lo : 16u;
			if (!f_read(trk_addr(sec) + PT_HDR + lo * PT_SIZE, buf, n * PT_SIZE))
				return false;
			for (uint32_t i = 0; i < n; i++) {
				if (pt_decode(&buf[i * PT_SIZE], out))
					return true;
				if (blank(&buf[i * PT_SIZE], PT_SIZE))
					return false;	// the end of the written slots
			}
		}
		// a sector of nothing readable: the next newer one
		if (sec == t.sec)
			return false;
		sec = (sec + 1u) % st.trk_sectors;
	}
	return false;
}

static int at_cmp(const nav_track_at_t *a, const nav_track_at_t *b)
{
	if (a->seq != b->seq)
		return a->seq < b->seq ? -1 : 1;
	return a->idx < b->idx ? -1 : a->idx > b->idx ? 1 : 0;
}

// The places of the oldest and newest points of a snapshot; false when it holds none
static bool trk_ends(const trk_snap_t *t, nav_track_at_t *oldest, nav_track_at_t *newest)
{
	uint32_t sec, seq;
	trk_oldest_sec(t, &sec, &seq);
	if (t->used > 0) {
		newest->seq = t->seq;
		newest->idx = (uint16_t)(t->used - 1u);
	} else if (seq < t->seq) {
		newest->seq = t->seq - 1u;	// a sector just opened, its first point not written yet
		newest->idx = (uint16_t)(PTS_PER_SECTOR - 1u);
	} else {
		return false;
	}
	oldest->seq = seq;
	oldest->idx = 0;
	return true;
}

bool navigate_track_ends(nav_track_at_t *oldest, nav_track_at_t *newest)
{
	trk_snap_t t;
	return trk_snap(&t) && trk_ends(&t, oldest, newest);
}

uint32_t navigate_track_after(const nav_track_at_t *after, uint32_t max, bool *from_oldest, nav_track_at_t *end,
			      bool (*fn)(const nav_point_t *p, const nav_track_at_t *at, void *ctx), void *ctx)
{
	trk_snap_t t;
	nav_track_at_t old, last;
	*from_oldest = true;
	if (!trk_snap(&t) || !trk_ends(&t, &old, &last))
		return 0;
	nav_track_at_t at = old;
	// The place itself is read again, not given: when its point has since been deleted, the first point after it
	// starts a segment, as every point does whose slot before it holds none (navigate_track_each)
	bool place = false, cut = false, gone = false;
	if (after != NULL && at_cmp(after, &old) >= 0 && at_cmp(after, &last) <= 0) {
		*from_oldest = false;
		*end = *after;
		if (at_cmp(after, &last) == 0)
			return 0;
		at = *after;
		place = true;
	}
	// The ring's sector for the place: the snapshot's sector, back by the sequences between them
	uint32_t sec = (t.sec + st.trk_sectors - (t.seq - at.seq) % st.trk_sectors) % st.trk_sectors, s;
	if (at.seq != t.seq && (!trk_header_gone(sec, &s, &gone) || s != at.seq))
		return 0;
	uint32_t n = 0;
	uint8_t buf[8 * PT_SIZE];
	while (n < max) {
		uint32_t used = at.seq == t.seq ? t.used : PTS_PER_SECTOR;
		if (gone && at.idx < used) {	// no point left in it: passed by without reading its slots
			at.idx = (uint16_t)(used - 1u);
			*end = at;
			at.idx = (uint16_t)used;
			place = false;
			cut = true;
		}
		while (at.idx < used && n < max) {
			uint32_t k = used - at.idx < 8u ? used - at.idx : 8u;
			if (!f_read(trk_addr(sec) + PT_HDR + at.idx * PT_SIZE, buf, k * PT_SIZE))
				return n;
			for (uint32_t i = 0; i < k && n < max; i++, at.idx++) {
				nav_point_t p;
				bool is = pt_decode(&buf[i * PT_SIZE], &p);
				*end = at;
				if (place || !is) {
					place = false;
					cut = !is;
					continue;
				}
				if (cut) {
					p.seg_start = true;
					cut = false;
				}
				n++;
				if (!fn(&p, &at, ctx))
					return n;
			}
		}
		if (at.seq == t.seq || at.idx < used)
			break;
		at.seq++;
		at.idx = 0;
		sec = (sec + 1u) % st.trk_sectors;
		if (!trk_header_gone(sec, &s, &gone) || s != at.seq)
			break;	// the ring came round onto it while this read
	}
	return n;
}

// --- Other stations heard on APRS (2.5): a ring as the track's, of their own sectors ---

// Now as nav_fix_t.time: the last fix's and the time since it came (false before the first fix); under LOCK
static bool clock_now(uint32_t now_ms, uint32_t *t)
{
	if (!nv.clock_ok)
		return false;
	*t = nv.clock_t + (now_ms - nv.clock_ms) / 1000u;
	return true;
}

static uint8_t ap_check(const uint8_t *r)
{
	uint8_t s = 0x5Au;
	for (uint32_t i = 0; i < AP_SIZE - 1u; i++)
		s = (uint8_t)(s + r[i]);
	return s;
}

static void ap_encode(uint8_t *r, const nav_aprs_pt_t *p)
{
	put32(&r[0], (uint32_t)p->lat);
	put32(&r[4], (uint32_t)p->lon);
	put32(&r[8], p->time);
	memset(&r[12], 0, NAV_APRS_CALL_LEN);
	memcpy(&r[12], p->call, strnlen(p->call, NAV_APRS_CALL_LEN));
	r[21] = p->direct ? AP_DIRECT : AP_DIGI;
	r[22] = p->course < 360u ? (uint8_t)(p->course / 2u) : 0xFFu;	// in steps of 2 degrees
	r[23] = ap_check(r);
}

static bool ap_decode(const uint8_t *r, nav_aprs_pt_t *p)
{
	if ((r[21] != AP_DIRECT && r[21] != AP_DIGI) || r[23] != ap_check(r))
		return false;
	p->direct = r[21] == AP_DIRECT;	// a log from before digipeated ones were logged has only these
	p->lat = (int32_t)get32(&r[0]);
	p->lon = (int32_t)get32(&r[4]);
	p->time = get32(&r[8]);
	p->course = r[22] < 180u ? (uint16_t)(r[22] * 2u) : NAV_COURSE_NONE;
	memcpy(p->call, &r[12], NAV_APRS_CALL_LEN);
	p->call[NAV_APRS_CALL_LEN] = '\0';
	return true;
}

static bool ap_header(uint32_t i, uint32_t *seq) { return ring_header(ap_addr(i), APRS_MAGIC, seq, NULL); }

// The log's sector before i in the ring
static uint32_t ap_prev(uint32_t i)
{
	return i == 0 ? st.aprs_sectors - 1u : i - 1u;
}

// Count the log's positions: the current sector's, then each older one in sequence down to a_start_seq
static void ap_count(void)
{
	uint32_t n = 0;
	if (st.a_have_cur && st.a_cur_seq >= st.a_start_seq) {
		n = st.a_cur_idx;
		uint32_t i = st.a_cur, seq = st.a_cur_seq;
		for (uint32_t k = 1; k < st.aprs_sectors; k++) {
			uint32_t s;
			i = ap_prev(i);
			if (seq == 0 || seq - 1u < st.a_start_seq || !ap_header(i, &s) || s != seq - 1u)
				break;
			seq = s;
			n += APS_PER_SECTOR;
		}
	}
	LOCK();
	st.a_points = n;
	UNLOCK();
}

// Append a position; opens (erases) the next sector of the ring when the current one is full
static bool ap_append(const nav_aprs_pt_t *p)
{
	if (!st.a_have_cur || st.a_cur_idx >= APS_PER_SECTOR || st.a_cur_seq < st.a_start_seq) {
		uint32_t next = st.a_have_cur ? (st.a_cur + 1u) % st.aprs_sectors : 0u;
		uint32_t seq = st.a_have_cur ? st.a_cur_seq + 1u : 1u;
		if (seq < st.a_start_seq)
			seq = st.a_start_seq;
		uint8_t h[AP_HDR];
		memset(h, 0xFF, sizeof h);
		put32(&h[0], APRS_MAGIC);
		put32(&h[4], seq);
		put32(&h[8], ~seq);
		if (!f_erase(ap_addr(next)) || !f_write(ap_addr(next), h, sizeof h))
			return false;
		LOCK();
		st.a_cur = next;
		st.a_cur_seq = seq;
		st.a_cur_idx = 0;
		st.a_have_cur = true;
		if (st.a_points > (st.aprs_sectors - 1u) * APS_PER_SECTOR)
			st.a_points = (st.aprs_sectors - 1u) * APS_PER_SECTOR;	// the ring came round onto the oldest
		UNLOCK();
	}
	uint8_t r[AP_SIZE];
	ap_encode(r, p);
	if (!f_write(ap_addr(st.a_cur) + AP_HDR + st.a_cur_idx * AP_SIZE, r, sizeof r))
		return false;
	LOCK();
	st.a_cur_idx++;
	st.a_points++;
	UNLOCK();
	return true;
}

void navigate_aprs_heard(const char *call, int32_t lat, int32_t lon, uint16_t course, bool direct, uint32_t now_ms)
{
	LOCK();
	uint32_t t;
	// the clock comes with a fix: nv.pos is where the radio was at the last one. Farther than the most APRS range
	// can be, the position would never be shown
	if (st.ready && st.aprs_sectors != 0 && nv.set.aprs && call != NULL && call[0] != '\0' && nv.aprs_qn < APRS_Q &&
	    clock_now(now_ms, &t) &&
	    nav_distance_m(nv.pos.lat, nv.pos.lon, lat, lon) <= NAV_APRS_RANGE_MAX * NAV_APRS_RANGE_STEP_M) {
		nav_aprs_pt_t *p = &nv.aprs_q[nv.aprs_qn++];
		p->lat = lat;
		p->lon = lon;
		p->time = t;
		p->course = course >= 1u && course <= 360u ? (uint16_t)(course % 360u) : NAV_COURSE_NONE;
		p->direct = direct;
		memset(p->call, 0, sizeof p->call);
		memcpy(p->call, call, strnlen(call, NAV_APRS_CALL_LEN));
	}
	UNLOCK();
}

uint32_t navigate_aprs_each(uint32_t now_ms, uint32_t back_s, bool (*fn)(const nav_aprs_pt_t *p, void *ctx), void *ctx)
{
	LOCK();
	uint32_t t = 0;
	bool ok = st.ready && st.a_have_cur && st.a_cur_seq >= st.a_start_seq && clock_now(now_ms, &t);
	uint32_t sec = st.a_cur, seq = st.a_cur_seq, used = st.a_cur_idx, start = st.a_start_seq;
	UNLOCK();
	if (!ok)
		return 0;
	uint32_t oldest = back_s != 0 && t > back_s ? t - back_s : 0u, n = 0;
	uint8_t buf[4 * AP_SIZE];
	for (uint32_t k = 0; k < st.aprs_sectors; k++) {
		uint32_t hi = used;
		while (hi > 0) {
			uint32_t lo = hi > 4u ? hi - 4u : 0u;
			if (!f_read(ap_addr(sec) + AP_HDR + lo * AP_SIZE, buf, (hi - lo) * AP_SIZE))
				return n;
			for (uint32_t i = hi; i-- > lo;) {
				nav_aprs_pt_t p;
				if (!ap_decode(&buf[(i - lo) * AP_SIZE], &p))
					continue;
				if (p.time < oldest)
					return n;	// logged in time order: the rest is older still
				n++;
				if (!fn(&p, ctx))
					return n;
			}
			hi = lo;
		}
		uint32_t s;
		sec = ap_prev(sec);
		if (seq == 0 || seq - 1u < start || !ap_header(sec, &s) || s != seq - 1u)
			break;
		seq = s;
		used = APS_PER_SECTOR;
	}
	return n;
}

void navigate_aprs_clear(void)
{
	LOCK();
	nv.req_aprs_clear = true;
	UNLOCK();
}

// --- Waypoints ---

static uint16_t wpt_check(const uint8_t *r)
{
	uint16_t s = 0;
	for (int i = 1; i < 32; i++) {
		if (i != 26 && i != 27)
			s = (uint16_t)(s + r[i]);
	}
	return (uint16_t)(s ^ 0xA55Au);
}

static void wpt_encode(uint8_t *r, const nav_wpt_t *w)
{
	memset(r, 0xFF, WPT_SIZE);
	r[0] = W_USED;
	r[1] = w->symbol == NAV_SYM_NONE ? 0xFFu : w->symbol;	// erased (0xFF): none
	put16(&r[2], w->number);
	memset(&r[4], 0, 12);
	memcpy(&r[4], w->name, strnlen(w->name, NAV_NAME_LEN));
	put32(&r[16], (uint32_t)w->lat);
	put32(&r[20], (uint32_t)w->lon);
	put16(&r[24], (uint16_t)w->alt_m);
	put32(&r[28], w->time);
	put16(&r[26], wpt_check(r));
}

static bool wpt_decode(const uint8_t *r, nav_wpt_t *w)
{
	if (r[0] != W_USED || get16(&r[26]) != wpt_check(r))
		return false;
	w->number = get16(&r[2]);
	memcpy(w->name, &r[4], NAV_NAME_LEN);
	w->name[NAV_NAME_LEN] = '\0';
	w->lat = (int32_t)get32(&r[16]);
	w->lon = (int32_t)get32(&r[20]);
	w->alt_m = (int16_t)get16(&r[24]);
	w->time = get32(&r[28]);
	w->symbol = r[1] == 0xFFu ? NAV_SYM_NONE : r[1];
	return w->number != 0;
}

// Every slot, 8 at a time: fn(slot, record) until it returns false. False when the flash can't be read
// Four slots a read: the UI walks the waypoints on its small stack (the map draws each one from here)
#define WPT_READ	4u
static bool wpt_slots(bool (*fn)(uint32_t slot, const uint8_t *r, void *ctx), void *ctx)
{
	uint8_t buf[WPT_READ * WPT_SIZE];
	for (uint32_t s = 0; s < WPT_SLOTS; s += WPT_READ) {
		if (!f_read(wpt_addr(s), buf, sizeof buf))
			return false;
		for (uint32_t i = 0; i < WPT_READ; i++) {
			if (!fn(s + i, &buf[i * WPT_SIZE], ctx))
				return true;
		}
	}
	return true;
}

typedef struct {
	bool (*fn)(const nav_wpt_t *w, void *ctx);
	void *ctx;
	uint16_t n;
} each_t;

static bool each_slot(uint32_t slot, const uint8_t *r, void *ctx)
{
	(void)slot;
	each_t *e = ctx;
	nav_wpt_t w;
	if (!wpt_decode(r, &w))
		return true;
	w.slot = (uint16_t)slot;
	e->n++;
	return e->fn(&w, e->ctx);
}

uint16_t navigate_wpt_each(bool (*fn)(const nav_wpt_t *w, void *ctx), void *ctx)
{
	if (!st.ready)
		return 0;
	each_t e = { fn, ctx, 0 };
	(void)wpt_slots(each_slot, &e);
	return e.n;
}

typedef struct {
	uint16_t number;
	bool found;
	uint32_t slot;
	nav_wpt_t w;
} find_t;

static bool find_slot(uint32_t slot, const uint8_t *r, void *ctx)
{
	find_t *f = ctx;
	nav_wpt_t w;
	if (wpt_decode(r, &w) && w.number == f->number) {
		f->found = true;
		f->slot = slot;
		w.slot = (uint16_t)slot;
		f->w = w;
		return false;
	}
	return true;
}

static bool wpt_locate(uint16_t number, find_t *f)
{
	memset(f, 0, sizeof *f);
	f->number = number;
	return st.ready && number != 0 && wpt_slots(find_slot, f) && f->found;
}

bool navigate_wpt_at(uint16_t slot, nav_wpt_t *out)
{
	uint8_t r[WPT_SIZE];
	if (!st.ready || slot >= WPT_SLOTS || !f_read(wpt_addr(slot), r, sizeof r) || !wpt_decode(r, out))
		return false;
	out->slot = slot;
	return true;
}

bool navigate_wpt_find(uint16_t number, nav_wpt_t *out)
{
	find_t f;
	if (!wpt_locate(number, &f))
		return false;
	*out = f.w;
	return true;
}

typedef struct {
	uint16_t count, max_number;
	uint32_t free_slot;		// the first blank slot, WPT_SLOTS for none
	uint8_t used[(NAV_NUMBER_MAX + 8) / 8];	// numbers in use (a free one after 999 wraps)
	uint32_t waste[WPT_SECTORS];	// per sector: slots neither blank nor in use (deleted, torn)
} survey_t;

static bool survey_slot(uint32_t slot, const uint8_t *r, void *ctx)
{
	survey_t *s = ctx;
	nav_wpt_t w;
	if (wpt_decode(r, &w)) {
		s->count++;
		if (w.number > s->max_number)
			s->max_number = w.number;
		if (w.number <= NAV_NUMBER_MAX)
			s->used[w.number / 8u] |= (uint8_t)(1u << (w.number % 8u));
	} else if (blank(r, WPT_SIZE)) {
		if (s->free_slot == WPT_SLOTS)
			s->free_slot = slot;
	} else {
		s->waste[slot / WPTS_PER_SECTOR]++;
	}
	return true;
}

static bool wpt_survey(survey_t *s)
{
	memset(s, 0, sizeof *s);
	s->free_slot = WPT_SLOTS;
	return wpt_slots(survey_slot, s);
}

// The lowest number not in use above the newest, wrapping after 999; 0 when all are taken
static uint16_t free_number(const survey_t *s)
{
	for (uint32_t k = 1; k <= NAV_NUMBER_MAX; k++) {
		uint16_t n = (uint16_t)((s->max_number + k - 1u) % NAV_NUMBER_MAX + 1u);
		if ((s->used[n / 8u] & (1u << (n % 8u))) == 0)
			return n;
	}
	return 0;
}

// Make room: rewrite the sector with the most wasted slots with them blank, through the journal (a power cut keeps
// the old sector or the new one). False when there is no waste or the shared buffer is taken
static uint8_t wpt_compact(const survey_t *s)
{
	uint32_t best = WPT_SECTORS, most = 0;
	for (uint32_t i = 0; i < WPT_SECTORS; i++) {
		if (s->waste[i] > most) {
			most = s->waste[i];
			best = i;
		}
	}
	if (best == WPT_SECTORS)
		return NAV_ERR_FULL;
	uint8_t *buf = storage_buffer_acquire();
	if (buf == NULL)
		return NAV_ERR_BUSY;
	uint32_t a = sec_addr(S_WPT + best);
	bool ok = f_read(a, buf, SECTOR);
	if (ok) {
		for (uint32_t i = 0; i < WPTS_PER_SECTOR; i++) {
			nav_wpt_t w;
			if (!wpt_decode(&buf[i * WPT_SIZE], &w))
				memset(&buf[i * WPT_SIZE], 0xFF, WPT_SIZE);
		}
		ok = storage_sector_write(a, buf);
	}
	storage_buffer_release();
	return ok ? NAV_OK : NAV_ERR_STORE;
}

// Write a waypoint into a blank slot (compacting first when there is none). renumber: a number already in use (the
// automatic numbers wrapped) moves on to a free one, and an automatic name with it
static uint8_t wpt_store(nav_wpt_t *w, bool renumber)
{
	survey_t s;
	if (!wpt_survey(&s))
		return NAV_ERR_STORE;
	if (renumber && w->number <= NAV_NUMBER_MAX && (s.used[w->number / 8u] & (1u << (w->number % 8u))) != 0) {
		char auto_name[NAV_NAME_LEN + 1];
		number_name(auto_name, w->number);
		bool was_auto = strcmp(w->name, auto_name) == 0;
		w->number = free_number(&s);
		if (w->number == 0)
			return NAV_ERR_FULL;
		if (was_auto)
			number_name(w->name, w->number);
	}
	if (s.free_slot == WPT_SLOTS) {
		uint8_t e = wpt_compact(&s);
		if (e != NAV_OK)
			return e;
		if (!wpt_survey(&s) || s.free_slot == WPT_SLOTS)
			return NAV_ERR_FULL;
	}
	uint8_t r[WPT_SIZE];
	wpt_encode(r, w);
	uint32_t a = wpt_addr(s.free_slot);
	// the record first, the state byte last: a cut leaves a slot that isn't blank and isn't used (compacted later)
	if (!f_write(a + 1u, &r[1], WPT_SIZE - 1u) || !f_write(a, &r[0], 1u))
		return NAV_ERR_STORE;
	return NAV_OK;
}

static bool wpt_kill(uint32_t slot)
{
	uint8_t z = W_DELETED;
	return f_write(wpt_addr(slot), &z, 1u);
}

// --- Courses (sectors 6-7), kept as the waypoints are ---
//
// A slot of 128 bytes: 0 state (as a waypoint's), 1 the count, 2-3 the number, 4-15 the name, 16-17 the check (the
// sum of bytes 1-127 but 16-17, XOR 0x5AA5), 18-117 the waypoint numbers, start to end, 118-127 0xFF. Read and written
// a piece at a time, never as a whole record: the UI reads courses on its small stack, and the housekeeping task
// writes them under the radio core's set-up, its deepest path

#define CRS_HDR		18u
#define CRS_PTS_END	(CRS_HDR + 2u * NAV_COURSE_POINTS)
#define CRS_CHUNK	32u

static uint32_t crs_addr(uint32_t slot) { return sec_addr(S_COURSE) + slot * COURSE_SIZE; }

// A course slot's state: its header into h (CRS_HDR bytes) and, checking the rest a piece at a time, its points as
// stored into pts when not NULL (2 * NAV_COURSE_POINTS bytes). CRS_USED: it holds a course; CRS_BLANK: never written
enum { CRS_USED, CRS_BLANK, CRS_WASTE, CRS_FAIL };
static int crs_read(uint32_t slot, uint8_t *h, uint8_t *pts)
{
	uint32_t a = crs_addr(slot);
	if (!f_read(a, h, CRS_HDR))
		return CRS_FAIL;
	bool blank = true;
	uint16_t sum = 0;
	for (uint32_t i = 0; i < CRS_HDR; i++) {
		blank = blank && h[i] == 0xFFu;
		if (i != 0 && i != 16 && i != 17)
			sum = (uint16_t)(sum + h[i]);
	}
	if (!blank && (h[0] != W_USED || h[1] > NAV_COURSE_POINTS))
		return CRS_WASTE;	// a deleted or torn one: the rest needs no reading
	uint8_t buf[CRS_CHUNK];
	for (uint32_t off = CRS_HDR; off < COURSE_SIZE; off += CRS_CHUNK) {
		uint32_t n = COURSE_SIZE - off < CRS_CHUNK ? COURSE_SIZE - off : CRS_CHUNK;
		if (!f_read(a + off, buf, n))
			return CRS_FAIL;
		for (uint32_t i = 0; i < n; i++) {
			blank = blank && buf[i] == 0xFFu;
			sum = (uint16_t)(sum + buf[i]);
			if (pts != NULL && off + i < CRS_PTS_END)
				pts[off + i - CRS_HDR] = buf[i];
		}
	}
	if (blank)
		return CRS_BLANK;
	return (uint16_t)(sum ^ 0x5AA5u) == get16(&h[16]) ? CRS_USED : CRS_WASTE;
}

static void crs_brief(const uint8_t *h, uint32_t slot, nav_course_brief_t *b)
{
	b->number = get16(&h[2]);
	memcpy(b->name, &h[4], NAV_NAME_LEN);
	b->name[NAV_NAME_LEN] = '\0';
	b->count = h[1];
	b->slot = (uint16_t)slot;
}

// A course slot into out, its points read straight into out->points and put in order there
static bool crs_load(uint32_t slot, nav_course_t *out)
{
	uint8_t h[CRS_HDR];
	uint8_t *raw = (uint8_t *)out->points;
	if (crs_read(slot, h, raw) != CRS_USED)
		return false;
	nav_course_brief_t b;
	crs_brief(h, slot, &b);
	out->number = b.number;
	memcpy(out->name, b.name, sizeof out->name);
	out->count = b.count;
	out->slot = b.slot;
	for (uint32_t i = 0; i < NAV_COURSE_POINTS; i++)
		out->points[i] = i < b.count ? (uint16_t)(raw[2 * i] | (raw[2 * i + 1] << 8)) : 0;
	return true;
}

// Write a course into a blank slot: the points, then the header, its state byte last (a cut leaves no course)
static bool crs_put(uint32_t slot, const nav_course_t *c)
{
	uint32_t a = crs_addr(slot);
	uint8_t count = c->count <= NAV_COURSE_POINTS ? c->count : NAV_COURSE_POINTS;
	uint8_t h[CRS_HDR];
	memset(h, 0, sizeof h);
	h[0] = W_USED;
	h[1] = count;
	put16(&h[2], c->number);
	memcpy(&h[4], c->name, strnlen(c->name, NAV_NAME_LEN));
	uint16_t sum = (uint16_t)((COURSE_SIZE - CRS_PTS_END) * 0xFFu);	// the tail stays erased
	for (uint32_t i = 1; i < 16; i++)
		sum = (uint16_t)(sum + h[i]);
	uint8_t buf[CRS_CHUNK];
	for (uint32_t off = 0; off < 2u * NAV_COURSE_POINTS; off += CRS_CHUNK) {
		uint32_t n = 2u * NAV_COURSE_POINTS - off < CRS_CHUNK ? 2u * NAV_COURSE_POINTS - off : CRS_CHUNK;
		for (uint32_t i = 0; i < n; i += 2) {
			uint32_t k = (off + i) / 2u;
			put16(&buf[i], k < count ? c->points[k] : 0xFFFFu);
			sum = (uint16_t)(sum + buf[i] + buf[i + 1]);
		}
		if (!f_write(a + CRS_HDR + off, buf, n))
			return false;
	}
	put16(&h[16], (uint16_t)(sum ^ 0x5AA5u));
	return f_write(a + 1u, &h[1], CRS_HDR - 1u) && f_write(a, &h[0], 1u);
}

uint8_t navigate_course_each(bool (*fn)(const nav_course_brief_t *c, void *ctx), void *ctx)
{
	if (!st.ready)
		return 0;
	uint8_t n = 0;
	for (uint32_t i = 0; i < COURSE_SLOTS; i++) {
		uint8_t h[CRS_HDR];
		if (crs_read(i, h, NULL) != CRS_USED)
			continue;
		nav_course_brief_t b;
		crs_brief(h, i, &b);
		n++;
		if (!fn(&b, ctx))
			break;
	}
	return n;
}

// The slot holding course number; false when none does
static bool crs_locate(uint16_t number, uint32_t *slot)
{
	if (!st.ready || number == 0)
		return false;
	for (uint32_t i = 0; i < COURSE_SLOTS; i++) {
		uint8_t h[CRS_HDR];
		if (crs_read(i, h, NULL) == CRS_USED && get16(&h[2]) == number) {
			*slot = i;
			return true;
		}
	}
	return false;
}

bool navigate_course_find(uint16_t number, nav_course_t *out)
{
	uint32_t slot;
	return crs_locate(number, &slot) && crs_load(slot, out);
}

bool navigate_course_at(uint16_t slot, nav_course_t *out)
{
	return st.ready && slot < COURSE_SLOTS && crs_load(slot, out);
}

bool navigate_course_brief_at(uint16_t slot, nav_course_brief_t *out)
{
	uint8_t h[CRS_HDR];
	if (!st.ready || slot >= COURSE_SLOTS || crs_read(slot, h, NULL) != CRS_USED)
		return false;
	crs_brief(h, slot, out);
	return true;
}

typedef struct {
	uint8_t count;
	uint32_t free_slot;		// the first blank slot, COURSE_SLOTS for none
	uint8_t used[(NAV_COURSE_NUMBER_MAX + 8) / 8];
	uint8_t waste[COURSE_SECTORS];
} crs_survey_t;

static bool crs_survey(crs_survey_t *s)
{
	memset(s, 0, sizeof *s);
	s->free_slot = COURSE_SLOTS;
	for (uint32_t i = 0; i < COURSE_SLOTS; i++) {
		uint8_t h[CRS_HDR];
		int k = crs_read(i, h, NULL);
		if (k == CRS_FAIL)
			return false;
		if (k == CRS_USED) {
			uint16_t number = get16(&h[2]);
			s->count++;
			if (number <= NAV_COURSE_NUMBER_MAX)
				s->used[number / 8u] |= (uint8_t)(1u << (number % 8u));
		} else if (k == CRS_BLANK) {
			if (s->free_slot == COURSE_SLOTS)
				s->free_slot = i;
		} else {
			s->waste[i / COURSES_PER_SECTOR]++;
		}
	}
	return true;
}

// The lowest free course number, 0 when all are taken
static uint16_t crs_free_number(const crs_survey_t *s)
{
	for (uint16_t n = 1; n <= NAV_COURSE_NUMBER_MAX; n++) {
		if ((s->used[n / 8u] & (1u << (n % 8u))) == 0)
			return n;
	}
	return 0;
}

static void crs_counts(void)
{
	crs_survey_t s;
	if (!crs_survey(&s))
		return;
	LOCK();
	st.course_count = s.count;
	st.next_course = crs_free_number(&s);
	UNLOCK();
}

static bool crs_valid(const uint8_t *r)
{
	uint16_t sum = 0;
	for (uint32_t i = 1; i < COURSE_SIZE; i++) {
		if (i != 16 && i != 17)
			sum = (uint16_t)(sum + r[i]);
	}
	return r[0] == W_USED && r[1] <= NAV_COURSE_POINTS && get16(&r[16]) == (uint16_t)(sum ^ 0x5AA5u);
}

// The sector with the most deleted or torn slots rewritten without them (through the storage journal, its buffer)
static uint8_t crs_compact(const crs_survey_t *s)
{
	uint32_t best = COURSE_SECTORS, most = 0;
	for (uint32_t i = 0; i < COURSE_SECTORS; i++) {
		if (s->waste[i] > most) {
			most = s->waste[i];
			best = i;
		}
	}
	if (best == COURSE_SECTORS)
		return NAV_ERR_COURSES_FULL;
	uint8_t *buf = storage_buffer_acquire();
	if (buf == NULL)
		return NAV_ERR_BUSY;
	uint32_t a = sec_addr(S_COURSE + best);
	bool ok = f_read(a, buf, SECTOR);
	if (ok) {
		for (uint32_t i = 0; i < COURSES_PER_SECTOR; i++) {
			if (!crs_valid(&buf[i * COURSE_SIZE]))
				memset(&buf[i * COURSE_SIZE], 0xFF, COURSE_SIZE);
		}
		ok = storage_sector_write(a, buf);
	}
	storage_buffer_release();
	return ok ? NAV_OK : NAV_ERR_STORE;
}

// A course into a blank slot (compacting first when there is none)
static uint8_t crs_store(const nav_course_t *c)
{
	crs_survey_t s;
	if (!crs_survey(&s))
		return NAV_ERR_STORE;
	if (s.free_slot == COURSE_SLOTS) {
		uint8_t e = crs_compact(&s);
		if (e != NAV_OK)
			return e;
		if (!crs_survey(&s) || s.free_slot == COURSE_SLOTS)
			return NAV_ERR_COURSES_FULL;
	}
	return crs_put(s.free_slot, c) ? NAV_OK : NAV_ERR_STORE;
}

static bool crs_kill(uint32_t slot)
{
	uint8_t z = W_DELETED;
	return f_write(crs_addr(slot), &z, 1u);
}

// A deleted waypoint leaves every course: its number goes to the next new waypoint, which no course chose
static nav_course_t crs_scratch;	// the housekeeping task's: a course record is too large for its stack
static uint8_t crs_drop_wpt(uint16_t number)
{
	for (uint32_t i = 0; i < COURSE_SLOTS; i++) {
		if (!crs_load(i, &crs_scratch))
			continue;
		uint8_t n = 0;
		for (uint8_t k = 0; k < crs_scratch.count; k++) {
			if (crs_scratch.points[k] != number)
				crs_scratch.points[n++] = crs_scratch.points[k];
		}
		if (n == crs_scratch.count)
			continue;
		crs_scratch.count = n;
		// the new record first, then the old one goes (a compaction keeps every used slot where it is)
		uint8_t e = crs_store(&crs_scratch);
		if (e != NAV_OK)
			return e;
		if (!crs_kill(i))
			return NAV_ERR_STORE;
	}
	return NAV_OK;
}

// --- Following a course: route[] holds its waypoints that exist, in the order gone to ---

static bool route_fill(const nav_wpt_t *w, void *ctx)
{
	const nav_course_t *c = ctx;
	for (uint32_t i = 0; i < c->count; i++) {
		if (c->points[i] == w->number) {
			route[i].lat = w->lat;
			route[i].lon = w->lon;
			route[i].alt = w->alt_m;
			route[i].number = w->number;
		}
	}
	return true;
}

// Build route[] from a course (reverse: from its end); how many points it has
static uint8_t route_build(nav_course_t *c, bool reverse)
{
	LOCK();
	route_n = 0;
	UNLOCK();
	for (uint32_t i = 0; i < NAV_COURSE_POINTS; i++)
		route[i].number = 0;
	(void)navigate_wpt_each(route_fill, c);
	uint8_t n = 0;
	for (uint32_t i = 0; i < c->count; i++) {
		if (route[i].number != 0)
			route[n++] = route[i];
	}
	for (uint32_t i = 0; reverse && i < n / 2u; i++) {
		route_pt_t t = route[i];
		route[i] = route[n - 1u - i];
		route[n - 1u - i] = t;
	}
	LOCK();
	route_n = n;
	UNLOCK();
	return n;
}

// The way along route[] from point leg to its end
static uint32_t route_rest(uint8_t leg)
{
	uint32_t m = 0;
	for (uint32_t i = leg; i + 1u < route_n; i++)
		m += nav_distance_m(route[i].lat, route[i].lon, route[i + 1u].lat, route[i + 1u].lon);
	return m;
}

// Go to point leg of route[]: its waypoint's name and the way on from it worked out here, outside the lock (the
// housekeeping task, the only one that changes route[])
static void route_go(uint8_t leg, bool done)
{
	char name[NAV_NAME_LEN + 1];
	nav_wpt_t w;
	if (leg < route_n && navigate_wpt_find(route[leg].number, &w))
		name_copy(name, w.name);
	else
		number_name(name, leg < route_n ? route[leg].number : 0);
	uint32_t rest = done ? 0 : route_rest(leg);
	LOCK();
	if (nv.target.kind == NAV_TARGET_COURSE && leg < route_n) {
		nv.target.leg = leg;
		nv.target.legs = route_n;
		nv.target.done = done;
		nv.target.lat = route[leg].lat;
		nv.target.lon = route[leg].lon;
		nv.target.alt_m = route[leg].alt;
		name_copy(nv.target.name, name);
		nv.target.rest_m = rest;
		nv.state_dirty = true;
		nv.serial++;
	}
	UNLOCK();
}

static void target_clear(void)
{
	memset(&nv.target, 0, sizeof nv.target);
	nv.target.alt_m = NAV_ALT_NONE;
	route_n = 0;
	nv.tb_measuring = false;
	nv.state_dirty = true;
	nv.serial++;
}

// Start (or, after a change, rebuild) the course followed: the point gone to stays the same waypoint where it can
static void course_start(uint16_t number, bool reverse, bool keep)
{
	nav_course_t c;
	LOCK();
	uint8_t leg = nv.target.leg;
	uint16_t want = keep && leg < route_n ? route[leg].number : 0;
	bool done = keep && nv.target.done;
	UNLOCK();
	uint8_t n = navigate_course_find(number, &c) ? route_build(&c, reverse) : 0;
	LOCK();
	if (n == 0) {
		if (keep || nv.target.kind == NAV_TARGET_COURSE)
			target_clear();
		set_error(NAV_ERR_NOT_FOUND);
		UNLOCK();
		return;
	}
	uint8_t at = keep ? (leg < n ? leg : (uint8_t)(n - 1u)) : 0;
	for (uint8_t i = 0; want != 0 && i < n; i++) {
		if (route[i].number == want) {
			at = i;
			break;
		}
	}
	nv.target.kind = NAV_TARGET_COURSE;
	nv.target.number = number;
	nv.target.reverse = reverse;
	name_copy(nv.target.course, c.name);
	UNLOCK();
	route_go(at, done && at == n - 1u);
}

// --- TracBack: back along the track, point by point ---

// The ring's sector holding the track sector with sequence seq, while the ring still has it, and its mark (no point
// left in it)
static bool trk_sec_gone(uint32_t seq, uint32_t *sec, bool *gone)
{
	LOCK();
	bool ok = st.have_cur && seq <= st.cur_seq && st.cur_seq - seq < st.trk_sectors && seq >= st.start_seq;
	uint32_t cur = st.cur, cur_seq = st.cur_seq;
	UNLOCK();
	if (!ok)
		return false;
	*sec = (cur + st.trk_sectors - (cur_seq - seq)) % st.trk_sectors;
	uint32_t s;
	return trk_header_gone(*sec, &s, gone) && s == seq;
}

static bool trk_sec_of(uint32_t seq, uint32_t *sec)
{
	bool gone;
	return trk_sec_gone(seq, sec, &gone);
}

// Track points from (seq, idx), that one first, back to the track's oldest, until fn returns false
typedef bool (*trk_back_fn)(uint32_t seq, uint32_t idx, const nav_point_t *p, void *ctx);
static void trk_back(uint32_t seq, uint32_t idx, trk_back_fn fn, void *ctx)
{
	uint32_t sec;
	if (idx >= PTS_PER_SECTOR || !trk_sec_of(seq, &sec))
		return;
	uint8_t buf[8 * PT_SIZE];
	bool gone = false;	// the sector's header says no point is left in it (deleted): its slots aren't read
	for (;;) {
		uint32_t hi = gone ? 0u : idx + 1u;
		while (hi > 0) {
			uint32_t lo = hi > 8u ? hi - 8u : 0u;
			if (!f_read(trk_addr(sec) + PT_HDR + lo * PT_SIZE, buf, (hi - lo) * PT_SIZE))
				return;
			for (uint32_t i = hi; i-- > lo;) {
				nav_point_t p;
				if (pt_decode(&buf[(i - lo) * PT_SIZE], &p) && !fn(seq, i, &p, ctx))
					return;
			}
			hi = lo;
		}
		LOCK();
		uint32_t start = st.start_seq;
		UNLOCK();
		uint32_t s;
		if (seq == 0 || seq - 1u < start)
			return;
		sec = trk_prev(sec);
		if (!trk_header_gone(sec, &s, &gone) || s != seq - 1u)
			return;
		seq = s;
		idx = PTS_PER_SECTOR - 1u;
	}
}

// One step back: from a point (or the radio), the first point back that is TB_STEP_M or more away from it, else the
// oldest; with the way along the track walked to get there
typedef struct {
	int32_t from_lat, from_lon;
	bool skip_first;		// the walk starts at the point stepped from: not a candidate
	bool any, found;
	int32_t prev_lat, prev_lon;
	uint32_t along;
	uint32_t seq, idx;
	nav_point_t p;
} tb_step_t;

static bool tb_visit(uint32_t seq, uint32_t idx, const nav_point_t *p, void *ctx)
{
	tb_step_t *t = ctx;
	if (t->any)
		t->along += nav_distance_m(t->prev_lat, t->prev_lon, p->lat, p->lon);
	bool first = !t->any;
	t->any = true;
	t->prev_lat = p->lat;
	t->prev_lon = p->lon;
	if (first && t->skip_first)
		return true;
	t->seq = seq;
	t->idx = idx;
	t->p = *p;
	if (nav_distance_m(t->from_lat, t->from_lon, p->lat, p->lon) >= TB_STEP_M) {
		t->found = true;
		return false;
	}
	return true;	// on: the oldest is the answer when none is far enough
}

static void tb_set(const tb_step_t *t, bool done)
{
	nv.target.kind = NAV_TARGET_TRACBACK;
	nv.target.number = 0;
	nv.target.lat = t->p.lat;
	nv.target.lon = t->p.lon;
	nv.target.alt_m = t->p.alt_m;
	nv.target.tb_seq = t->seq;
	nv.target.tb_idx = (uint16_t)t->idx;
	nv.target.done = done;
	nv.state_dirty = true;
	nv.serial++;
}

// Start TracBack from the radio's position: the first point back far enough, then the way from it to the start is
// measured a pass at a time (navigate_poll)
static void tracback_start(void)
{
	LOCK();
	bool ok = nv.have_fix && st.have_cur && st.cur_seq >= st.start_seq && st.points > 0;
	tb_step_t t;
	memset(&t, 0, sizeof t);
	t.from_lat = nv.pos.lat;
	t.from_lon = nv.pos.lon;
	uint32_t seq = st.cur_seq, idx = st.cur_idx;
	if (idx > PTS_PER_SECTOR)
		idx = PTS_PER_SECTOR;
	if (idx == 0) {
		// the newest sector has no point yet: from the end of the one before
		ok = ok && seq > st.start_seq;
		seq--;
		idx = PTS_PER_SECTOR;
	}
	idx--;
	UNLOCK();
	if (!ok) {
		LOCK();
		set_error(nv.have_fix ? NAV_ERR_NOT_FOUND : NAV_ERR_NO_FIX);
		UNLOCK();
		return;
	}
	trk_back(seq, idx, tb_visit, &t);
	LOCK();
	if (!t.any) {
		set_error(NAV_ERR_NOT_FOUND);
	} else {
		memset(&nv.target, 0, sizeof nv.target);
		tb_set(&t, false);
		nv.target.rest_m = NAV_REST_UNKNOWN;
		nv.tb_measuring = true;
		nv.m_seq = t.seq;
		nv.m_idx = t.idx;
		nv.m_lat = t.p.lat;
		nv.m_lon = t.p.lon;
		nv.m_sum = 0;
		nv.tb_stepped = 0;
		route_n = 0;
	}
	UNLOCK();
}

// The point gone to is reached: the next one back
static void tracback_step(void)
{
	LOCK();
	tb_step_t t;
	memset(&t, 0, sizeof t);
	t.from_lat = nv.target.lat;
	t.from_lon = nv.target.lon;
	t.skip_first = true;
	uint32_t seq = nv.target.tb_seq, idx = nv.target.tb_idx;
	UNLOCK();
	trk_back(seq, idx, tb_visit, &t);
	LOCK();
	if (nv.target.kind == NAV_TARGET_TRACBACK) {
		if (!t.any || (t.seq == seq && t.idx == idx) || (!t.found && t.along == 0)) {
			nv.target.done = true;	// nothing further back: the start
			nv.target.rest_m = 0;
		} else {
			tb_set(&t, false);
			nv.tb_stepped += t.along;
			if (!nv.tb_measuring)
				nv.target.rest_m = nv.m_sum > nv.tb_stepped ? nv.m_sum - nv.tb_stepped : 0;
		}
		nv.leg_serial++;
		nv.state_dirty = true;
		nv.serial++;
	}
	UNLOCK();
}

typedef struct {
	int32_t lat, lon;
	uint32_t sum, n, seq, idx;
	bool end;
} tb_measure_t;

static bool tb_measure_visit(uint32_t seq, uint32_t idx, const nav_point_t *p, void *ctx)
{
	tb_measure_t *m = ctx;
	if (m->n++ >= TB_MEASURE_PTS) {
		m->end = false;
		return false;	// this pass's share: on from here next pass
	}
	m->sum += nav_distance_m(m->lat, m->lon, p->lat, p->lon);
	m->lat = p->lat;
	m->lon = p->lon;
	m->seq = seq;
	m->idx = idx;
	return true;
}

// TracBack's way back to the start, TB_MEASURE_PTS points a pass, so a long track costs no long pause
static void tracback_measure(void)
{
	LOCK();
	bool on = nv.tb_measuring && nv.target.kind == NAV_TARGET_TRACBACK;
	tb_measure_t m = { nv.m_lat, nv.m_lon, 0, 0, nv.m_seq, nv.m_idx, true };
	UNLOCK();
	if (!on)
		return;
	trk_back(m.seq, m.idx, tb_measure_visit, &m);
	LOCK();
	if (nv.tb_measuring && nv.target.kind == NAV_TARGET_TRACBACK) {
		nv.m_sum += m.sum;
		nv.m_lat = m.lat;
		nv.m_lon = m.lon;
		nv.m_seq = m.seq;
		nv.m_idx = m.idx;
		if (m.end) {
			nv.tb_measuring = false;
			nv.target.rest_m = nv.m_sum > nv.tb_stepped ? nv.m_sum - nv.tb_stepped : 0;
			nv.serial++;
		}
	}
	UNLOCK();
}

// --- The state log ---

static uint32_t crc_of(const uint8_t *p, uint32_t n)
{
	return storage_crc32(0, p, n);
}

// A panning speed the map has (0xFF in a record from before it)
static bool pan_ok(uint8_t p)
{
	return p >= NAV_PAN_MIN && p <= NAV_PAN_MAX;
}

// A track log spacing the settings allow: NAV_LOG_M_MIN to NAV_LOG_M_MAX in steps of NAV_LOG_M_STEP
static bool log_m_ok(uint8_t m)
{
	return m >= NAV_LOG_M_MIN && m <= NAV_LOG_M_MAX && (m - NAV_LOG_M_MIN) % NAV_LOG_M_STEP == 0;
}

// An APRS range the settings allow, in its steps (0xFF in a record from before it)
static bool aprs_range_ok(uint8_t r)
{
	return r >= 1u && r <= NAV_APRS_RANGE_MAX;
}

// The state record (128 bytes): 0 magic, 4 sequence, 8 flags (bit 0 log on, 1 magnetic, 2 track up, 3 reverse,
// 4 done), 9 zoom, 10 target kind, 11 variation, 12 target number, 14 target name, 26 its lat, 30 lon, 34 odometer,
// 38 moving s, 42 stopped s, 46 max km/h, 48 max and 50 min height, 52 the track's start sequence, 56 UTC offset,
// 57 course leg, 58 target height, 60 ascent, 64 descent, 68 TracBack's point (sequence, 72 slot), 74 the way on,
// 78 the course's name, 90 the track log's spacing (0xFF in a record from before it: the default), 91 the panning
// speed, 92 the APRS log's start sequence, 96 APRS stations, 97 APRS range, 98 APRS heard, 99 Old APRS tracks, 100
// not used (left erased: the firmware this one grew from keeps a map setting there), 101 the contour lines hidden;
// 124 CRC
static void state_encode(uint8_t *r)
{
	memset(r, 0xFF, STATE_SIZE);
	put32(&r[0], STATE_MAGIC);
	put32(&r[4], st.state_seq);
	LOCK();
	// bit 0 (the track log on) stays 0: the log is on at every start, so the record keeps nothing of it
	r[8] = (uint8_t)(0xE0u | (nv.set.magnetic ? 2u : 0u) | (nv.set.track_up ? 4u : 0u) |
			 (nv.target.reverse ? 8u : 0u) | (nv.target.done ? 16u : 0u));
	r[9] = nv.zoom;
	r[10] = nv.target.kind;
	r[11] = (uint8_t)nv.set.variation;
	put16(&r[12], nv.target.number);
	memset(&r[14], 0, 12);
	memcpy(&r[14], nv.target.name, strnlen(nv.target.name, NAV_NAME_LEN));
	put32(&r[26], (uint32_t)nv.target.lat);
	put32(&r[30], (uint32_t)nv.target.lon);
	put32(&r[34], nv.trip.odo_m);
	put32(&r[38], nv.trip.moving_s);
	put32(&r[42], nv.trip.stopped_s);
	put16(&r[46], nv.trip.max_kmh);
	put16(&r[48], (uint16_t)nv.trip.alt_max);
	put16(&r[50], (uint16_t)nv.trip.alt_min);
	r[56] = (uint8_t)nv.set.utc_q;
	r[57] = nv.target.leg;
	put16(&r[58], (uint16_t)nv.target.alt_m);
	put32(&r[60], nv.trip.ascent_m);
	put32(&r[64], nv.trip.descent_m);
	put32(&r[68], nv.target.tb_seq);
	put16(&r[72], nv.target.tb_idx);
	put32(&r[74], nv.target.rest_m);
	memset(&r[78], 0, 12);
	memcpy(&r[78], nv.target.course, strnlen(nv.target.course, NAV_NAME_LEN));
	r[90] = nv.set.log_m;
	r[91] = nv.set.pan;
	r[96] = nv.set.aprs ? 1u : 0u;
	r[97] = nv.set.aprs_range;
	r[98] = nv.set.aprs_simplex ? 1u : 0u;
	r[99] = nv.set.aprs_old ? 1u : 0u;
	r[101] = nv.set.topo_hidden ? 1u : 0u;
	r[102] = nv.set.names_hidden ? 1u : 0u;
	UNLOCK();
	put32(&r[52], st.start_seq);
	put32(&r[92], st.a_start_seq);
	put32(&r[STATE_SIZE - 4u], crc_of(r, STATE_SIZE - 4u));
}

static bool state_decode(const uint8_t *r)
{
	if (get32(&r[0]) != STATE_MAGIC || get32(&r[STATE_SIZE - 4u]) != crc_of(r, STATE_SIZE - 4u))
		return false;
	st.state_seq = get32(&r[4]);
	nv.set.magnetic = (r[8] & 2u) != 0;
	nv.set.track_up = (r[8] & 4u) != 0;
	nv.zoom = r[9] <= NAV_ZOOM_AUTO ? r[9] : NAV_ZOOM_DEFAULT;
	nv.set.variation = (int8_t)r[11];
	nv.set.utc_q = (int8_t)r[56];
	nv.set.log_m = log_m_ok(r[90]) ? r[90] : NAV_LOG_M_DEFAULT;
	nv.set.pan = pan_ok(r[91]) ? r[91] : NAV_PAN_DEFAULT;
	nv.set.aprs = r[96] == 1u;	// 0xFF in a record from before it: off
	nv.set.aprs_range = aprs_range_ok(r[97]) ? r[97] : NAV_APRS_RANGE_DEFAULT;
	nv.set.aprs_simplex = r[98] == 1u;	// 0xFF from before it: All
	nv.set.aprs_old = r[99] == 1u;		// and the last day's
	nv.set.topo_hidden = r[101] == 1u;	// 0xFF from before it: shown
	nv.set.names_hidden = r[102] == 1u;	// the same
	st.a_start_seq = get32(&r[92]) == 0xFFFFFFFFu ? 0u : get32(&r[92]);
	memset(&nv.target, 0, sizeof nv.target);
	nv.target.kind = r[10] <= NAV_TARGET_TRACBACK ? r[10] : NAV_TARGET_NONE;
	nv.target.number = get16(&r[12]);
	memcpy(nv.target.name, &r[14], NAV_NAME_LEN);
	nv.target.lat = (int32_t)get32(&r[26]);
	nv.target.lon = (int32_t)get32(&r[30]);
	nv.target.alt_m = (int16_t)get16(&r[58]);
	nv.target.reverse = (r[8] & 8u) != 0;
	nv.target.done = (r[8] & 16u) != 0;
	nv.target.leg = r[57];
	nv.target.tb_seq = get32(&r[68]);
	nv.target.tb_idx = get16(&r[72]);
	nv.target.rest_m = get32(&r[74]);
	memcpy(nv.target.course, &r[78], NAV_NAME_LEN);
	nv.trip.odo_m = get32(&r[34]);
	nv.trip.moving_s = get32(&r[38]);
	nv.trip.stopped_s = get32(&r[42]);
	nv.trip.max_kmh = get16(&r[46]);
	nv.trip.alt_max = (int16_t)get16(&r[48]);
	nv.trip.alt_min = (int16_t)get16(&r[50]);
	nv.trip.ascent_m = get32(&r[60]);
	nv.trip.descent_m = get32(&r[64]);
	st.start_seq = get32(&r[52]);
	return true;
}

static bool state_save(uint32_t now_ms)
{
	uint32_t a = sec_addr(S_STATE);
	if (st.state_slot >= STATES_PER_SECTOR) {
		if (!f_erase(a))
			return false;
		st.state_slot = 0;
	}
	st.state_seq++;
	uint8_t r[STATE_SIZE];
	state_encode(r);
	// the CRC last: a cut leaves a record that doesn't count, and the one before it does
	if (!f_write(a + st.state_slot * STATE_SIZE, r, STATE_SIZE - 4u) ||
	    !f_write(a + st.state_slot * STATE_SIZE + STATE_SIZE - 4u, &r[STATE_SIZE - 4u], 4u))
		return false;
	st.state_slot++;
	LOCK();
	nv.state_dirty = nv.dirty_seen = nv.trip_dirty = false;
	nv.trip_saved_ms = now_ms;
	UNLOCK();
	return true;
}

static void state_load(void)
{
	uint8_t r[STATE_SIZE];
	st.state_slot = STATES_PER_SECTOR;
	for (uint32_t i = 0; i < STATES_PER_SECTOR; i++) {
		if (!f_read(sec_addr(S_STATE) + i * STATE_SIZE, r, sizeof r))
			return;
		if (blank(r, sizeof r)) {
			st.state_slot = i;
			return;
		}
		(void)state_decode(r);	// the newest good one wins: they are in order
	}
}

// --- Start-up ---

static bool header_ok(void)
{
	uint8_t h[16];
	return f_read(sec_addr(S_HEADER), h, sizeof h) && get32(&h[0]) == AREA_MAGIC && get32(&h[4]) == AREA_VERSION &&
	       get32(&h[8]) == st.trk_sectors + S_TRACK + st.aprs_sectors && get32(&h[12]) == crc_of(h, 12);
}

// The first run (or a broken header): empty the header, state and waypoint sectors and write a header. The track
// sectors are left: they are erased one at a time as the ring reaches them, and the old ones never count again
// because the track starts above the highest sequence there
static bool format(void)
{
	uint32_t top = 0, atop = 0;
	for (uint32_t i = 0; i < st.trk_sectors; i++) {
		uint32_t s;
		if (trk_header(i, &s) && s > top)
			top = s;
	}
	for (uint32_t i = 0; i < st.aprs_sectors; i++) {	// the APRS log too: what was in it stays out of the new one
		uint32_t s;
		if (ap_header(i, &s) && s > atop)
			atop = s;
	}
	st.a_start_seq = atop + 1u;
	for (uint32_t s = 0; s < S_TRACK; s++) {
		if (!f_erase(sec_addr(s)))
			return false;
	}
	uint8_t h[16];
	put32(&h[0], AREA_MAGIC);
	put32(&h[4], AREA_VERSION);
	put32(&h[8], st.trk_sectors + S_TRACK + st.aprs_sectors);
	put32(&h[12], crc_of(h, 12));
	st.start_seq = top + 1u;
	st.state_slot = 0;
	return f_write(sec_addr(S_HEADER), h, sizeof h);
}

void navigate_set_lock(void (*lock)(void), void (*unlock)(void))
{
	lock_fn = lock != NULL ? lock : nolock;
	unlock_fn = unlock != NULL ? unlock : nolock;
}

static void trip_clear(void)
{
	memset(&nv.trip, 0, sizeof nv.trip);
	nv.trip.alt_max = nv.trip.alt_min = NAV_ALT_NONE;
	nv.anchor = false;
	nv.ms_acc = 0;
	nv.alt_have = false;
}

bool navigate_init(uint32_t now_ms)
{
	memset(&st, 0, sizeof st);
	memset(&nv, 0, sizeof nv);
	nv.log_on = true;	// at every start (Record tracks), whatever it was before: not saved
	nv.zoom = NAV_ZOOM_DEFAULT;
	nv.set.utc_q = NAV_UTC_NONE;
	nv.set.log_m = NAV_LOG_M_DEFAULT;
	nv.set.pan = NAV_PAN_DEFAULT;
	nv.set.aprs_range = NAV_APRS_RANGE_DEFAULT;
	nv.target.alt_m = NAV_ALT_NONE;
	route_n = 0;
	trip_clear();
	nv.trip_saved_ms = now_ms;
	const hal_flash_map_t *m = storage_map();
	if (!storage_ready() || m == NULL || board.flash == NULL || board.flash->erase_size != SECTOR ||
	    m->navigate_size < (S_TRACK + MIN_TRACK_SECTORS) * SECTOR || m->navigate_addr % SECTOR != 0 ||
	    m->navigate_size % SECTOR != 0 || m->navigate_addr > board.flash->size ||
	    m->navigate_size > board.flash->size - m->navigate_addr)
		return false;
	st.base = m->navigate_addr;
	// The APRS log's sectors come off the track's end: an area from before it keeps its waypoints, and the track its
	// points but those in them
	uint32_t total = m->navigate_size / SECTOR;
	st.aprs_sectors = (total - S_TRACK) / 8u;
	if (st.aprs_sectors > APRS_SECTORS_MAX)
		st.aprs_sectors = APRS_SECTORS_MAX;
	if (st.aprs_sectors < 2u)
		st.aprs_sectors = 0;
	st.trk_sectors = total - S_TRACK - st.aprs_sectors;
	if (!header_ok()) {
		if (!format())
			return false;
	} else {
		state_load();
	}
	// The newest track sector
	for (uint32_t i = 0; i < st.trk_sectors; i++) {
		uint32_t s;
		if (trk_header(i, &s) && (!st.have_cur || s > st.cur_seq)) {
			st.have_cur = true;
			st.cur = i;
			st.cur_seq = s;
		}
	}
	if (st.have_cur)
		st.cur_idx = trk_used(st.cur);
	trk_count();
	// The APRS log's newest sector, as the track's
	for (uint32_t i = 0; i < st.aprs_sectors; i++) {
		uint32_t s;
		if (ap_header(i, &s) && (!st.a_have_cur || s > st.a_cur_seq)) {
			st.a_have_cur = true;
			st.a_cur = i;
			st.a_cur_seq = s;
		}
	}
	if (st.a_have_cur)
		st.a_cur_idx = ring_used(ap_addr(st.a_cur), AP_SIZE, APS_PER_SECTOR);
	ap_count();
	survey_t s;
	if (wpt_survey(&s)) {
		st.wpt_count = s.count;
		st.next_number = free_number(&s);
	}
	st.ready = true;
	crs_counts();
	// a course followed before the restart: its route again (the poll), TracBack's way back measured again
	if (nv.target.kind == NAV_TARGET_COURSE)
		nv.route_rebuild = true;
	if (nv.target.kind == NAV_TARGET_TRACBACK && !nv.target.done) {
		nv.tb_measuring = true;
		nv.m_seq = nv.target.tb_seq;
		nv.m_idx = nv.target.tb_idx;
		nv.m_lat = nv.target.lat;
		nv.m_lon = nv.target.lon;
		nv.m_sum = nv.tb_stepped = 0;
		nv.target.rest_m = NAV_REST_UNKNOWN;
	}
	nv.serial++;
	return true;
}

// --- Fixes: the trip computer and the track log ---

void navigate_fix(const nav_fix_t *f, uint32_t now_ms)
{
	LOCK();
	if (f == NULL) {
		nv.good_run = nv.fair_run = false;
		if (nv.have_fix && now_ms - nv.fix_ms >= NAV_FIX_STALE_MS) {
			nv.have_fix = false;
			nv.gps_lock = false;
			nv.moving = false;
			nv.trip_ms = 0;
			nv.serial++;
		}
		if (nv.logged_any && now_ms - nv.log_ms >= GAP_MS)
			nv.gap = true;
		UNLOCK();
		return;
	}
	nv.pos = *f;
	nv.fix_ms = now_ms;
	nv.have_fix = true;
	// The lock: a run of good fixes, or a long one of 3D fixes
	bool three_d = f->mode == 0 || f->mode >= 3;
	bool good = three_d && (f->sats == 0 || f->sats >= LOCK_SATS) && (f->hdop10 == 0 || f->hdop10 <= LOCK_HDOP10);
	if (!good) {
		nv.good_run = false;
	} else if (!nv.good_run) {
		nv.good_run = true;
		nv.good_ms = now_ms;
	}
	if (!three_d) {
		nv.fair_run = false;
	} else if (!nv.fair_run) {
		nv.fair_run = true;
		nv.fair_ms = now_ms;
	}
	if ((nv.good_run && now_ms - nv.good_ms >= LOCK_GOOD_MS) || (nv.fair_run && now_ms - nv.fair_ms >= LOCK_FAIR_MS))
		nv.gps_lock = true;
	if (f->time != 0) {
		nv.clock_ok = true;
		nv.clock_t = f->time;
		nv.clock_ms = now_ms;
	}
	nv.moving = f->speed_kmh != NAV_SPEED_NONE && f->speed_kmh >= 1u;
	// The trip computer's clocks: the time since the last fix, moving or standing
	if (nv.trip_ms != 0) {
		uint32_t dt = now_ms - nv.trip_ms;
		nv.ms_acc += dt > TRIP_DT_MAX_MS ? TRIP_DT_MAX_MS : dt;
		uint32_t s = nv.ms_acc / 1000u;
		nv.ms_acc %= 1000u;
		if (nv.moving)
			nv.trip.moving_s += s;
		else
			nv.trip.stopped_s += s;
	}
	nv.trip_ms = now_ms;
	// The odometer in steps, so a GPS that wanders while standing adds nothing
	if (!nv.anchor) {
		nv.anchor = true;
		nv.a_lat = f->lat;
		nv.a_lon = f->lon;
	} else {
		uint32_t d = nav_distance_m(nv.a_lat, nv.a_lon, f->lat, f->lon);
		if (d >= (nv.moving ? ODO_STEP_MOVING_M : ODO_STEP_M)) {
			nv.trip.odo_m += d;
			nv.a_lat = f->lat;
			nv.a_lon = f->lon;
		}
	}
	if (f->speed_kmh != NAV_SPEED_NONE && f->speed_kmh > nv.trip.max_kmh)
		nv.trip.max_kmh = f->speed_kmh;
	if (f->alt_m != NAV_ALT_NONE) {
		if (nv.trip.alt_max == NAV_ALT_NONE || f->alt_m > nv.trip.alt_max)
			nv.trip.alt_max = f->alt_m;
		if (nv.trip.alt_min == NAV_ALT_NONE || f->alt_m < nv.trip.alt_min)
			nv.trip.alt_min = f->alt_m;
		// Ascent and descent from the height smoothed (a quarter of each change a fix), counted once it has moved
		// CLIMB_STEP_M from where the last count left it: a GPS height wanders a few meters even standing still
		int32_t a16 = (int32_t)f->alt_m * 16;
		if (!nv.alt_have) {
			nv.alt_have = true;
			nv.alt_f16 = a16;
			nv.alt_ref = f->alt_m;
		} else {
			nv.alt_f16 += (a16 - nv.alt_f16) / 4;
		}
		int32_t h = nv.alt_f16 / 16;
		if (h - nv.alt_ref >= CLIMB_STEP_M) {
			nv.trip.ascent_m += (uint32_t)(h - nv.alt_ref);
			nv.alt_ref = h;
		} else if (nv.alt_ref - h >= CLIMB_STEP_M) {
			nv.trip.descent_m += (uint32_t)(nv.alt_ref - h);
			nv.alt_ref = h;
		}
	}
	nv.trip_dirty = true;
	// A course: on to its next point once this one is reached, or passed close by (nearer the next one than it is)
	uint8_t next_leg = 0xFFu;
	bool course_end = false;
	if (nv.target.kind == NAV_TARGET_COURSE && !nv.target.done && nv.target.leg < route_n) {
		uint8_t leg = nv.target.leg;
		uint32_t d = nav_distance_m(f->lat, f->lon, route[leg].lat, route[leg].lon);
		bool more = leg + 1u < route_n, reached = d < COURSE_ARRIVE_M;
		if (!reached && more && d < COURSE_PASS_M)
			reached = nav_distance_m(f->lat, f->lon, route[leg + 1u].lat, route[leg + 1u].lon) <
				  nav_distance_m(route[leg].lat, route[leg].lon, route[leg + 1u].lat, route[leg + 1u].lon);
		if (reached) {
			if (more)
				next_leg = (uint8_t)(leg + 1u);
			else
				course_end = true;
		}
	}
	if (course_end) {
		nv.target.done = true;
		nv.target.rest_m = 0;
		nv.leg_serial++;
		nv.state_dirty = true;
	}
	bool tb = nv.target.kind == NAV_TARGET_TRACBACK && !nv.target.done &&
		  nav_distance_m(f->lat, f->lon, nv.target.lat, nv.target.lon) < TB_ARRIVE_M;
	// The track log, on a lock it trusts: a point once moved far enough, the first one after start-up or a gap starting
	// a segment
	bool log = false, seg = false;
	if (nv.log_on && nv.gps_lock && st.ready && !st.failed) {
		if (!nv.logged_any || nv.gap) {
			log = seg = true;
		} else if (now_ms - nv.log_ms >= LOG_MIN_MS &&
			   nav_distance_m(nv.log_lat, nv.log_lon, f->lat, f->lon) >= nv.set.log_m) {
			log = true;
		}
	}
	nv.serial++;
	UNLOCK();
	if (next_leg != 0xFFu) {
		route_go(next_leg, false);
		LOCK();
		nv.leg_serial++;
		UNLOCK();
	}
	if (tb)
		tracback_step();
	if (!log)
		return;
	nav_point_t p = { f->lat, f->lon, f->alt_m, f->time, seg };
	if (!trk_append(&p)) {
		LOCK();
		set_error(NAV_ERR_STORE);
		UNLOCK();
		return;
	}
	LOCK();
	nv.logged_any = true;
	nv.gap = false;
	nv.log_lat = f->lat;
	nv.log_lon = f->lon;
	nv.log_ms = now_ms;
	nv.serial++;
	UNLOCK();
}

// --- Requests ---

static uint16_t mark(bool here, int32_t lat, int32_t lon, const char *name, uint8_t symbol)
{
	LOCK();
	uint8_t e = !st.ready ? NAV_ERR_OFF : here && !nv.have_fix ? NAV_ERR_NO_FIX : st.failed ? NAV_ERR_STORE :
		    nv.req_mark ? NAV_ERR_BUSY : st.wpt_count >= NAV_WPT_MAX || st.next_number == 0 ? NAV_ERR_FULL : NAV_OK;
	uint16_t number = 0;
	if (e == NAV_OK) {
		number = st.next_number;
		memset(&nv.mark, 0, sizeof nv.mark);
		nv.mark.number = number;
		if (name != NULL && name[0] != '\0')
			name_copy(nv.mark.name, name);
		else
			number_name(nv.mark.name, number);
		nv.mark.lat = here ? nv.pos.lat : lat;
		nv.mark.lon = here ? nv.pos.lon : lon;
		nv.mark.alt_m = here ? nv.pos.alt_m : NAV_ALT_NONE;
		nv.mark.time = nv.have_fix ? nv.pos.time : 0;
		nv.mark.symbol = symbol;
		nv.req_mark = true;
		// the next one's number: the one after, wrapping; navigate_poll finds a free one if that is taken
		st.next_number = (uint16_t)(number % NAV_NUMBER_MAX + 1u);
		nv.serial++;
	} else {
		set_error(e);
	}
	UNLOCK();
	return number;
}

uint16_t navigate_mark(const char *name)
{
	return mark(true, 0, 0, name, NAV_SYM_NONE);
}

uint16_t navigate_mark_at(int32_t lat, int32_t lon, const char *name)
{
	return mark(false, lat, lon, name, NAV_SYM_NONE);
}

uint16_t navigate_mark_sym(bool here, int32_t lat, int32_t lon, const char *name, uint8_t symbol)
{
	return mark(here, lat, lon, name, symbol);
}

bool navigate_wpt_delete(uint16_t number)
{
	LOCK();
	bool ok = st.ready && nv.req_delete == 0 && number != 0;
	if (ok)
		nv.req_delete = number;
	else
		set_error(st.ready ? NAV_ERR_BUSY : NAV_ERR_OFF);
	UNLOCK();
	return ok;
}

static bool queue_request(bool *req)
{
	LOCK();
	bool ok = st.ready && !*req;
	if (ok)
		*req = true;
	else
		set_error(st.ready ? NAV_ERR_BUSY : NAV_ERR_OFF);
	UNLOCK();
	return ok;
}

bool navigate_wpt_clear(void) { return queue_request(&nv.req_wpt_clear); }
bool navigate_course_clear(void) { return queue_request(&nv.req_course_clear); }
bool navigate_track_trim(void) { return queue_request(&nv.req_track_trim); }
bool navigate_wpt_trim(void) { return queue_request(&nv.req_wpt_trim); }
bool navigate_aprs_trim(void) { return queue_request(&nv.req_aprs_trim); }

bool navigate_wpt_rename(uint16_t number, const char *name)
{
	LOCK();
	bool ok = st.ready && nv.req_rename == 0 && number != 0 && name != NULL && name[0] != '\0';
	if (ok) {
		nv.req_rename = number;
		name_copy(nv.rename, name);
	} else {
		set_error(st.ready ? NAV_ERR_BUSY : NAV_ERR_OFF);
	}
	UNLOCK();
	return ok;
}

static void target_set(uint8_t kind, uint16_t number, const char *name, int32_t lat, int32_t lon, int16_t alt)
{
	LOCK();
	target_clear();
	nv.target.kind = kind;
	nv.target.number = number;
	name_copy(nv.target.name, name);
	nv.target.lat = lat;
	nv.target.lon = lon;
	nv.target.alt_m = alt;
	UNLOCK();
}

bool navigate_goto_wpt(uint16_t number)
{
	nav_wpt_t w;
	if (!navigate_wpt_find(number, &w)) {
		LOCK();
		set_error(NAV_ERR_NOT_FOUND);
		UNLOCK();
		return false;
	}
	target_set(NAV_TARGET_WPT, w.number, w.name, w.lat, w.lon, w.alt_m);
	return true;
}

void navigate_goto_point(int32_t lat, int32_t lon, const char *name)
{
	target_set(NAV_TARGET_POINT, 0, name, lat, lon, NAV_ALT_NONE);
}

void navigate_stop(void)
{
	target_set(NAV_TARGET_NONE, 0, NULL, 0, 0, NAV_ALT_NONE);
}

bool navigate_goto_course(uint16_t number, bool reverse)
{
	LOCK();
	bool ok = st.ready && number != 0 && nv.req_goto_course == 0;
	if (ok) {
		nv.req_goto_course = number;
		nv.goto_reverse = reverse;
	} else {
		set_error(st.ready ? NAV_ERR_BUSY : NAV_ERR_OFF);
	}
	UNLOCK();
	return ok;
}

bool navigate_tracback(void)
{
	LOCK();
	uint8_t e = !st.ready ? NAV_ERR_OFF : !nv.have_fix ? NAV_ERR_NO_FIX : st.points == 0 ? NAV_ERR_NOT_FOUND : NAV_OK;
	if (e == NAV_OK)
		nv.req_tracback = true;
	else
		set_error(e);
	UNLOCK();
	return e == NAV_OK;
}

uint16_t navigate_course_save(const nav_course_t *c)
{
	LOCK();
	uint8_t e = !st.ready ? NAV_ERR_OFF : st.failed ? NAV_ERR_STORE : nv.req_course ? NAV_ERR_BUSY :
		    c->number == 0 && (st.course_count >= NAV_COURSE_MAX || st.next_course == 0) ? NAV_ERR_COURSES_FULL : NAV_OK;
	uint16_t number = 0;
	if (e == NAV_OK) {
		nv.course_req = *c;
		if (nv.course_req.count > NAV_COURSE_POINTS)
			nv.course_req.count = NAV_COURSE_POINTS;
		if (c->number == 0) {
			nv.course_req.number = st.next_course;
			st.next_course = 0;	// until the poll has written it and counted again
		}
		number = nv.course_req.number;
		nv.req_course = true;
	} else {
		set_error(e);
	}
	UNLOCK();
	return number;
}

bool navigate_course_delete(uint16_t number)
{
	LOCK();
	bool ok = st.ready && number != 0 && nv.req_course_delete == 0;
	if (ok)
		nv.req_course_delete = number;
	else
		set_error(st.ready ? NAV_ERR_BUSY : NAV_ERR_OFF);
	UNLOCK();
	return ok;
}

uint8_t navigate_route_each(bool (*fn)(int32_t lat, int32_t lon, int16_t alt, void *ctx), void *ctx)
{
	uint8_t n = 0;
	for (uint8_t i = 0; i < NAV_COURSE_POINTS; i++) {
		LOCK();
		bool ok = nv.target.kind == NAV_TARGET_COURSE && i < route_n;
		int32_t lat = route[i].lat, lon = route[i].lon;
		int16_t alt = route[i].alt;
		UNLOCK();
		if (!ok)
			break;
		n++;
		if (!fn(lat, lon, alt, ctx))
			break;
	}
	return n;
}

void navigate_set_settings(const nav_settings_t *set)
{
	nav_settings_t s = *set;
	if (!log_m_ok(s.log_m))
		s.log_m = NAV_LOG_M_DEFAULT;
	if (!pan_ok(s.pan))
		s.pan = NAV_PAN_DEFAULT;
	if (!aprs_range_ok(s.aprs_range))
		s.aprs_range = NAV_APRS_RANGE_DEFAULT;
	LOCK();
	if (memcmp(&nv.set, &s, sizeof nv.set) != 0) {
		nv.set = s;
		nv.state_dirty = true;
		nv.serial++;
	}
	UNLOCK();
}

void navigate_track_clear(void)
{
	LOCK();
	nv.req_clear = true;
	UNLOCK();
}

void navigate_trip_reset(void)
{
	LOCK();
	nv.req_trip_reset = true;
	UNLOCK();
}

void navigate_set_log(bool on)
{
	LOCK();
	if (nv.log_on != on) {
		nv.log_on = on;
		nv.gap = true;	// the track goes on as a new segment when it starts again
		nv.serial++;	// not saved: on again at the next start
	}
	UNLOCK();
}

void navigate_set_zoom(uint8_t zoom)
{
	LOCK();
	if (zoom <= NAV_ZOOM_AUTO && zoom != nv.zoom) {
		nv.zoom = zoom;
		nv.state_dirty = true;
		nv.serial++;
	}
	UNLOCK();
}

void navigate_view(nav_view_t *out)
{
	LOCK();
	out->ready = st.ready;
	out->log_on = nv.log_on;
	out->gps_lock = nv.gps_lock;
	out->fix = nv.have_fix;
	out->pos = nv.pos;
	out->fix_ms = nv.fix_ms;
	out->moving = nv.moving;
	out->target = nv.target;
	out->trip = nv.trip;
	out->wpt_count = st.wpt_count;
	out->points = st.points;
	out->capacity = st.ready ? capacity() : 0;
	out->aprs_points = st.a_points;
	out->aprs_capacity = st.ready && st.aprs_sectors != 0 ? (st.aprs_sectors - 1u) * APS_PER_SECTOR : 0u;
	out->zoom = nv.zoom;
	out->set = nv.set;
	out->course_count = st.course_count;
	out->leg_serial = nv.leg_serial;
	out->serial = nv.serial;
	out->last_error = nv.last_error;
	out->error_serial = nv.error_serial;
	out->marked = nv.marked;
	out->marked_serial = nv.marked_serial;
	UNLOCK();
}

// --- The housekeeping side of the requests ---

static void do_mark(void)
{
	LOCK();
	nav_wpt_t w = nv.mark;
	UNLOCK();
	uint8_t e = wpt_store(&w, true);
	LOCK();
	nv.req_mark = false;
	if (e == NAV_OK) {
		st.wpt_count++;
		nv.marked = w.number;
		nv.marked_serial++;
		if (w.number >= st.next_number)
			st.next_number = (uint16_t)(w.number % NAV_NUMBER_MAX + 1u);
		nv.serial++;
	} else {
		set_error(e);
	}
	UNLOCK();
}

// A waypoint goes: out of every course first, so a cut in between leaves it in none rather than its number in a course
// (where the next new waypoint, which gets the number, would take its place)
static void do_delete(uint16_t number)
{
	find_t f;
	uint8_t e = wpt_locate(number, &f) ? crs_drop_wpt(number) : NAV_ERR_NOT_FOUND;
	if (e == NAV_OK && !wpt_kill(f.slot))
		e = NAV_ERR_STORE;
	LOCK();
	if (e == NAV_OK) {
		st.wpt_count--;
		if (nv.target.kind == NAV_TARGET_WPT && nv.target.number == number)
			target_clear();
		if (nv.target.kind == NAV_TARGET_COURSE)
			nv.route_rebuild = true;
		nv.serial++;
	} else {
		set_error(e);
	}
	UNLOCK();
}

static void do_rename(uint16_t number, const char *name)
{
	find_t f;
	uint8_t e = NAV_ERR_NOT_FOUND;
	if (wpt_locate(number, &f)) {
		nav_wpt_t w = f.w;
		name_copy(w.name, name);
		// the new record goes into a blank slot first, then the old one goes: a cut in between leaves both, never
		// neither (a compaction keeps every used slot where it is, so f.slot still holds the old one)
		e = wpt_store(&w, false);
		if (e == NAV_OK && !wpt_kill(f.slot))
			e = NAV_ERR_STORE;
	}
	LOCK();
	if (e == NAV_OK) {
		if (nv.target.kind == NAV_TARGET_WPT && nv.target.number == number) {
			name_copy(nv.target.name, name);
			nv.state_dirty = true;
		}
		if (nv.target.kind == NAV_TARGET_COURSE)
			nv.route_rebuild = true;	// a waypoint of it: its new slot, maybe its name
		nv.serial++;
	} else {
		set_error(e);
	}
	UNLOCK();
}

// The UI's course (nv.course_req, which it leaves alone while req_course is set) written: the new record first, then
// the old one goes. A cut in between leaves both, never neither (a compaction keeps every used slot where it is)
static void do_course_save(void)
{
	const nav_course_t *c = &nv.course_req;
	uint32_t old;
	bool had = crs_locate(c->number, &old);
	uint8_t e = crs_store(c);
	if (e == NAV_OK && had && !crs_kill(old))
		e = NAV_ERR_STORE;
	crs_counts();
	LOCK();
	nv.req_course = false;
	if (e == NAV_OK) {
		if (nv.target.kind == NAV_TARGET_COURSE && nv.target.number == c->number)
			nv.route_rebuild = true;
		nv.serial++;
	} else {
		set_error(e);
	}
	UNLOCK();
}

static void do_course_delete(uint16_t number)
{
	uint32_t slot;
	uint8_t e = crs_locate(number, &slot) ? (crs_kill(slot) ? NAV_OK : NAV_ERR_STORE) : NAV_ERR_NOT_FOUND;
	crs_counts();
	LOCK();
	if (e == NAV_OK) {
		if (nv.target.kind == NAV_TARGET_COURSE && nv.target.number == number)
			target_clear();
		nv.serial++;
	} else {
		set_error(e);
	}
	UNLOCK();
}

// Every course, or every waypoint and every course: their sectors erased, the courses first (a cut in between leaves
// waypoints in no course, never a course holding numbers the next new waypoints get). The numbers start again at 1
static void do_clear(bool wpts)
{
	bool ok = true;
	for (uint32_t s = 0; ok && s < COURSE_SECTORS; s++)
		ok = f_erase(sec_addr(S_COURSE + s));
	for (uint32_t s = 0; ok && wpts && s < WPT_SECTORS; s++)
		ok = f_erase(sec_addr(S_WPT + s));
	crs_counts();
	survey_t w;
	bool counted = wpts && wpt_survey(&w);
	LOCK();
	if (counted) {
		st.wpt_count = w.count;
		st.next_number = free_number(&w);
	}
	if (nv.target.kind == NAV_TARGET_COURSE || (wpts && nv.target.kind == NAV_TARGET_WPT))
		target_clear();
	if (!ok)
		set_error(NAV_ERR_STORE);
	nv.serial++;
	UNLOCK();
}

// The oldest quarter of the track goes: it starts that many sectors further on, as a clear starts it after the newest
// (2.4). TracBack on that part ends at its next step, as it does after a clear
static void do_track_trim(void)
{
	LOCK();
	bool ok = st.have_cur && st.cur_seq >= st.start_seq;
	uint32_t sec = st.cur, seq = st.cur_seq, start = st.start_seq;
	UNLOCK();
	if (!ok)
		return;
	uint32_t oldest = seq;	// back through the headers to the track's oldest sector (as navigate_track_oldest)
	for (uint32_t k = 1; k < st.trk_sectors; k++) {
		uint32_t s, prev = trk_prev(sec);
		if (oldest == 0 || oldest - 1u < start || !trk_header(prev, &s) || s != oldest - 1u)
			break;
		sec = prev;
		oldest = s;
	}
	uint32_t full = seq - oldest;	// the sectors before the one being filled
	if (full == 0)
		return;
	uint32_t drop = (full + 1u) / 4u;
	if (drop == 0)
		drop = 1;
	if (drop > full)
		drop = full;
	LOCK();
	st.start_seq = oldest + drop;
	nv.state_dirty = true;
	UNLOCK();
	trk_count();
	LOCK();
	nv.serial++;
	UNLOCK();
}

// The APRS log's oldest quarter goes, as the track's: whole sectors, at least one, never the one being filled
static void do_aprs_trim(void)
{
	LOCK();
	bool ok = st.a_have_cur && st.a_cur_seq >= st.a_start_seq;
	uint32_t sec = st.a_cur, seq = st.a_cur_seq, start = st.a_start_seq;
	UNLOCK();
	if (!ok)
		return;
	uint32_t oldest = seq;
	for (uint32_t k = 1; k < st.aprs_sectors; k++) {
		uint32_t s, prev = ap_prev(sec);
		if (oldest == 0 || oldest - 1u < start || !ap_header(prev, &s) || s != oldest - 1u)
			break;
		sec = prev;
		oldest = s;
	}
	uint32_t full = seq - oldest, drop = (full + 1u) / 4u;
	if (full == 0)
		return;
	drop = drop == 0 ? 1u : drop > full ? full : drop;
	LOCK();
	st.a_start_seq = oldest + drop;
	nv.state_dirty = true;
	UNLOCK();
	ap_count();
	LOCK();
	nv.serial++;
	UNLOCK();
}

#if CONFIG_NAV_FORGET
// --- The track's points of a time span deleted (navigate_track_forget), a few sectors a pass ---

// One sector of the pass: each of its points in the span deleted. Its flags byte goes to zero first, one byte that
// a power cut leaves whole or not a point's, and no state of the slot after that reads as a point; then the slot is
// written over with zeros, the ones next to each other in one write. *wrote: it wrote; *left: a point is left in it
// (or it couldn't be read). False: a write failed
static bool forget_sector(uint32_t sec, uint32_t used, uint32_t from, uint32_t to, bool *wrote, bool *left)
{
	uint8_t buf[8 * PT_SIZE];
	for (uint32_t lo = 0; lo < used; lo += 8u) {
		uint32_t n = used - lo < 8u ? used - lo : 8u, run = n;	// run: the first of the slots to write (n: none)
		uint32_t a = trk_addr(sec) + PT_HDR + lo * PT_SIZE;
		if (!f_read(a, buf, n * PT_SIZE)) {
			*left = true;
			return true;
		}
		for (uint32_t i = 0; i <= n; i++) {
			nav_point_t p;
			bool is = i < n && pt_decode(&buf[i * PT_SIZE], &p);
			if (is && p.time >= from && p.time < to) {
				memset(&buf[i * PT_SIZE], 0, PT_SIZE);
				if (!f_write(a + i * PT_SIZE + PT_FLAGS_AT, &buf[i * PT_SIZE], 1u))
					return false;
				*wrote = true;
				if (run == n)
					run = i;
				continue;
			}
			if (is)
				*left = true;
			if (run != n) {
				if (!f_write(a + run * PT_SIZE, &buf[run * PT_SIZE], (i - run) * PT_SIZE))
					return false;
				run = n;
			}
		}
	}
	return true;
}

// A pass of the first span waiting: FORGET_SECTORS sectors on from where the last pass stopped (it ends after one it
// wrote in), from the track's oldest sector to the one being filled. A sector left without a point gets its header's
// mark; at the end the track starts after the oldest ones left so (2.4), and a track without any point is cleared
static void forget_step(void)
{
	LOCK();
	bool any = nv.fg_n != 0;
	uint32_t from = nv.fg_q[0].from, to = nv.fg_q[0].to;
	UNLOCK();
	if (!any)
		return;
	trk_snap_t t;
	bool track = trk_snap(&t), done = !track, empty = false;
	if (track && !nv.fg_run) {
		uint32_t sec;
		trk_oldest_sec(&t, &sec, &nv.fg_seq);
		nv.fg_keep = nv.fg_seq;
		nv.fg_run = nv.fg_lead = true;
	}
	for (uint32_t k = 0; !done && k < FORGET_SECTORS; k++) {
		uint32_t seq = nv.fg_seq, sec;
		bool last = seq >= t.seq, gone = false, wrote = false, left = false;
		// (a sector the track no longer has, cleared, trimmed or come round over since the pass began: nothing left)
		if (seq <= t.seq && trk_sec_gone(seq, &sec, &gone) && !gone) {
			if (!forget_sector(sec, last ? t.used : PTS_PER_SECTOR, from, to, &wrote, &left))
				break;
			uint8_t z = 0;
			if (!left && !last && !f_write(trk_addr(sec) + TRK_GONE_AT, &z, 1u))
				break;
		}
		if (left)
			nv.fg_lead = false;
		else if (nv.fg_lead && !last)
			nv.fg_keep = seq + 1u;
		nv.fg_seq = seq + 1u;
		if (last) {
			done = true;
			empty = nv.fg_lead && !left;
		} else if (wrote) {
			break;
		}
	}
	if (st.failed) {	// a write failed: nothing more is written, and what waits goes (not counted as done)
		LOCK();
		nv.fg_n = 0;
		nv.fg_run = false;
		set_error(NAV_ERR_STORE);
		UNLOCK();
		return;
	}
	if (!done)
		return;
	bool recount = false;
	LOCK();
	if (track && empty && st.have_cur) {	// as a clear leaves it
		st.start_seq = st.cur_seq + 1u;
		st.cur_idx = PTS_PER_SECTOR;
		st.points = 0;
		nv.logged_any = false;
		nv.state_dirty = true;
	} else if (track && nv.fg_keep > st.start_seq) {
		st.start_seq = nv.fg_keep;
		nv.state_dirty = true;
		recount = true;
	}
	for (uint8_t i = 1; i < nv.fg_n; i++)
		nv.fg_q[i - 1u] = nv.fg_q[i];
	if (nv.fg_n != 0)
		nv.fg_n--;
	nv.fg_done++;
	nv.fg_run = false;
	UNLOCK();
	if (recount)
		trk_count();
	LOCK();
	nv.serial++;
	UNLOCK();
}

bool navigate_track_forget(uint32_t from, uint32_t to)
{
	LOCK();
	bool ok = st.ready && !st.failed && to > from && nv.fg_n < NAV_FORGET_MAX;
	if (ok) {
		nv.fg_q[nv.fg_n].from = from;
		nv.fg_q[nv.fg_n].to = to;
		nv.fg_n++;
	}
	UNLOCK();
	return ok;
}

void navigate_track_forgets(uint8_t *waiting, uint16_t *done)
{
	LOCK();
	*waiting = nv.fg_n;
	*done = nv.fg_done;
	UNLOCK();
}
#endif	// CONFIG_NAV_FORGET

// The oldest waypoint (by when it was marked, then by number), one pass over the slots
typedef struct {
	bool any;
	uint32_t time;
	uint16_t number;
} oldest_t;

static bool oldest_slot(uint32_t slot, const uint8_t *r, void *ctx)
{
	(void)slot;
	oldest_t *o = ctx;
	nav_wpt_t w;
	if (wpt_decode(r, &w) && (!o->any || w.time < o->time || (w.time == o->time && w.number < o->number))) {
		o->any = true;
		o->time = w.time;
		o->number = w.number;
	}
	return true;
}

// The NAV_TRIM_WPTS oldest waypoints go, one at a time as a delete does (out of every course first)
static void do_wpt_trim(void)
{
	for (uint32_t k = 0; k < NAV_TRIM_WPTS && !st.failed; k++) {
		oldest_t o = { false, 0, 0 };
		if (!wpt_slots(oldest_slot, &o) || !o.any)
			break;
		do_delete(o.number);
	}
}

void navigate_poll(uint32_t now_ms)
{
	if (!st.ready)
		return;
	LOCK();
	bool mark = nv.req_mark;
	uint16_t del = nv.req_delete, ren = nv.req_rename;
	char name[NAV_NAME_LEN + 1];
	memcpy(name, nv.rename, sizeof name);
	bool clear = nv.req_clear, reset = nv.req_trip_reset;
	bool wpt_clear = nv.req_wpt_clear, course_clear = nv.req_course_clear;
	bool track_trim = nv.req_track_trim, wpt_trim = nv.req_wpt_trim;
	bool course = nv.req_course, tracback = nv.req_tracback, rebuild = nv.route_rebuild;
	uint16_t course_del = nv.req_course_delete, go_course = nv.req_goto_course;
	bool go_reverse = nv.goto_reverse;
	nv.req_delete = nv.req_rename = nv.req_course_delete = nv.req_goto_course = 0;
	nv.req_clear = nv.req_trip_reset = nv.req_tracback = nv.route_rebuild = false;
	nv.req_wpt_clear = nv.req_course_clear = nv.req_track_trim = nv.req_wpt_trim = false;
	bool aprs_clear = nv.req_aprs_clear, aprs_trim = nv.req_aprs_trim;
	nav_aprs_pt_t aq[APRS_Q];
	uint8_t an = nv.aprs_qn;
	memcpy(aq, nv.aprs_q, sizeof aq);
	nv.req_aprs_clear = nv.req_aprs_trim = false;
	nv.aprs_qn = 0;
	UNLOCK();
	if (aprs_clear) {
		LOCK();
		if (st.a_have_cur) {
			st.a_start_seq = st.a_cur_seq + 1u;
			st.a_cur_idx = APS_PER_SECTOR;	// the next position opens a new sector, the log's first
		}
		st.a_points = 0;
		nv.state_dirty = true;
		nv.serial++;
		UNLOCK();
	}
	for (uint8_t k = 0; k < an && !st.failed; k++) {
		bool ok = ap_append(&aq[k]);
		LOCK();
		if (!ok)
			set_error(NAV_ERR_STORE);
		nv.serial++;
		UNLOCK();
	}
	if (mark)
		do_mark();
	if (del != 0)
		do_delete(del);
	if (ren != 0)
		do_rename(ren, name);
	if (course)
		do_course_save();
	if (course_del != 0)
		do_course_delete(course_del);
	if (wpt_clear || course_clear)
		do_clear(wpt_clear);
	if (wpt_trim)
		do_wpt_trim();
	if (track_trim)
		do_track_trim();
	if (aprs_trim)
		do_aprs_trim();
	if (go_course != 0) {
		LOCK();
		target_clear();
		UNLOCK();
		course_start(go_course, go_reverse, false);
	} else if (rebuild) {
		LOCK();
		bool on = nv.target.kind == NAV_TARGET_COURSE;
		uint16_t number = nv.target.number;
		bool reverse = nv.target.reverse;
		UNLOCK();
		if (on)
			course_start(number, reverse, true);
	}
	if (tracback)
		tracback_start();
	tracback_measure();
#if CONFIG_NAV_FORGET
	forget_step();
#endif
	if (clear) {
		LOCK();
		if (st.have_cur) {
			st.start_seq = st.cur_seq + 1u;
			st.cur_idx = PTS_PER_SECTOR;	// the next point opens a new sector, the track's first
		}
		st.points = 0;
		nv.logged_any = false;
		nv.state_dirty = true;
		nv.serial++;
		UNLOCK();
	}
	if (reset) {
		LOCK();
		trip_clear();
		nv.trip_ms = 0;
		nv.state_dirty = true;
		nv.serial++;
		UNLOCK();
	}
	if (st.failed)
		return;
	LOCK();
	if (nv.state_dirty && !nv.dirty_seen) {
		nv.dirty_seen = true;
		nv.dirty_ms = now_ms;
	}
	bool due = (nv.state_dirty && now_ms - nv.dirty_ms >= SAVE_SOON_MS) ||
		   (nv.trip_dirty && now_ms - nv.trip_saved_ms >= SAVE_TRIP_MS);
	UNLOCK();
	if (due && !state_save(now_ms)) {
		LOCK();
		set_error(NAV_ERR_STORE);
		UNLOCK();
	}
}

void navigate_flush(uint32_t now_ms)
{
	if (!st.ready || st.failed)
		return;
	navigate_poll(now_ms);
	LOCK();
	bool due = nv.state_dirty || nv.trip_dirty;
	UNLOCK();
	if (due)
		(void)state_save(now_ms);
}

#endif
