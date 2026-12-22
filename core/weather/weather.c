// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The air where the radio is (weather.h)
#include <string.h>
#include "weather/weather.h"
#include "position/nmea.h"
#include "aprs/aprs_fmt.h"

// MDA: the address, then 20 fields. 1-2 pressure in inches of mercury, I; 3-4 in bars, B; 5-6 air temperature, C;
// 7-8 water temperature, C; 9 relative humidity, %; 10 absolute humidity; 11-12 dew point, C; 13-14 wind direction,
// degrees true, T; 15-16 magnetic, M; 17-18 wind speed in knots, N; 19-20 in m/s, M
#define MDA_FIELDS	21

// What a reading's values may be: APRS's ranges with some room
#define PRESS_MIN	3000	// 0.1 hPa
#define PRESS_MAX	11000
#define TEMP_MIN	-600	// 0.1 C
#define TEMP_MAX	700

static void nolock(void) {}
static void (*lock_fn)(void) = nolock;
static void (*unlock_fn)(void) = nolock;
#define LOCK()		lock_fn()
#define UNLOCK()	unlock_fn()

static struct {
	weather_t w;		// the instrument's
	bool valid;
	uint32_t serial;
	bool host;		// the instrument's readings count
	uint8_t aprs;		// WEATHER_APRS_*
	char own[WEATHER_CALL_LEN + 1];	// our callsign without its SSID
	struct {
		weather_report_t r;
		uint32_t ms;
		bool used;
	} st[WEATHER_APRS_MAX];
} wx;

void weather_set_lock(void (*lock)(void), void (*unlock)(void))
{
	lock_fn = lock != NULL ? lock : nolock;
	unlock_fn = unlock != NULL ? unlock : nolock;
}

void weather_init(void)
{
	LOCK();
	memset(&wx, 0, sizeof(wx));
	wx.host = true;
	wx.aprs = WEATHER_APRS_ALL;
	UNLOCK();
}

void weather_set_sources(bool host, uint8_t aprs, const char *own_call)
{
	char own[WEATHER_CALL_LEN + 1];
	size_t n = 0;
	while (own_call != NULL && own_call[n] != '\0' && own_call[n] != '-' && n < WEATHER_CALL_LEN) {
		char c = own_call[n];
		own[n++] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
	}
	own[n] = '\0';
	LOCK();
	bool changed = wx.host != host || wx.aprs != aprs || strcmp(wx.own, own) != 0;
	wx.host = host;
	wx.aprs = aprs < WEATHER_APRS_COUNT ? aprs : WEATHER_APRS_ALL;
	memcpy(wx.own, own, sizeof own);
	if (changed)
		wx.serial++;	// a reader works out again which reading it has
	UNLOCK();
}

// A decimal field with an optional sign, x 10^scale and rounded to the nearest; false when empty or malformed
static bool number(const char *s, size_t n, uint8_t scale, int32_t *out)
{
	bool neg = n > 0 && s[0] == '-';
	if (n > 0 && (s[0] == '-' || s[0] == '+')) {
		s++;
		n--;
	}
	uint32_t v;
	if (!nmea_number(s, n, (uint8_t)(scale + 1u), &v) || v > (uint32_t)INT32_MAX - 5u) {
		return false;
	}
	int32_t r = (int32_t)((v + 5u) / 10u);
	*out = neg ? -r : r;
	return true;
}

// Field i holds a number and its unit field (i + 1) is empty or unit
static bool field(const char **f, const uint8_t *fl, uint8_t nf, uint8_t i, char unit, uint8_t scale, int32_t *out)
{
	if (i >= nf || fl[i] == 0) {
		return false;
	}
	if (unit != 0 && i + 1u < nf && fl[i + 1u] != 0 && (fl[i + 1u] != 1 || f[i + 1u][0] != unit)) {
		return false;
	}
	return number(f[i], fl[i], scale, out);
}

bool weather_nmea(const char *s, size_t n, uint32_t now_ms)
{
	const char *f[MDA_FIELDS];
	uint8_t fl[MDA_FIELDS];
	uint8_t nf = nmea_fields(s, n, f, fl, MDA_FIELDS);
	if (nf == 0 || fl[0] != 5 || memcmp(f[0] + 2, "MDA", 3) != 0) {	// a talker, then MDA
		return false;
	}
	weather_t w;
	memset(&w, 0, sizeof(w));
	w.temp_c10 = WEATHER_TEMP_NONE;
	w.rh10 = WEATHER_U16_NONE;
	w.dew_c10 = WEATHER_TEMP_NONE;
	w.wind_from = WEATHER_U16_NONE;
	w.wind_dms = WEATHER_U16_NONE;
	w.ms = now_ms;
	int32_t v;
	if (field(f, fl, nf, 3, 'B', 4, &v)) {
		w.press_hpa10 = (uint16_t)(v >= PRESS_MIN && v <= PRESS_MAX ? v : 0);	// bar x 10^4 is hPa x 10
	} else if (field(f, fl, nf, 1, 'I', 3, &v) && v > 0) {
		v = (int32_t)(((int64_t)v * 338639 + 500000) / 1000000);	// 0.001 inHg to 0.1 hPa
		w.press_hpa10 = (uint16_t)(v >= PRESS_MIN && v <= PRESS_MAX ? v : 0);
	}
	if (field(f, fl, nf, 5, 'C', 1, &v) && v >= TEMP_MIN && v <= TEMP_MAX) {
		w.temp_c10 = (int16_t)v;
	}
	if (field(f, fl, nf, 9, 0, 1, &v) && v >= 0 && v <= 1000) {
		w.rh10 = (uint16_t)v;
	}
	if (field(f, fl, nf, 11, 'C', 1, &v) && v >= TEMP_MIN && v <= TEMP_MAX) {
		w.dew_c10 = (int16_t)v;
	}
	if (field(f, fl, nf, 13, 'T', 0, &v) && v >= 0 && v <= 360) {
		w.wind_from = (uint16_t)(v % 360);
	}
	if (field(f, fl, nf, 19, 'M', 1, &v) && v >= 0 && v < 1000) {
		w.wind_dms = (uint16_t)v;
	} else if (field(f, fl, nf, 17, 'N', 1, &v) && v >= 0 && v < 2000) {
		w.wind_dms = (uint16_t)(((uint32_t)v * 5144u + 5000u) / 10000u);	// 0.1 knot to 0.1 m/s
	}
	if (w.temp_c10 == WEATHER_TEMP_NONE && w.press_hpa10 == 0) {
		return true;	// a weather sentence, with nothing we use in it
	}
	w.from = WEATHER_FROM_HOST;
	w.dist_m = WEATHER_DIST_NONE;
	w.bearing = WEATHER_U16_NONE;
	LOCK();
	wx.w = w;
	wx.valid = true;
	wx.serial++;
	UNLOCK();
	return true;
}

static bool fresh(uint32_t at, uint32_t now_ms, uint32_t stale_ms)
{
	return (int32_t)(now_ms - at) < (int32_t)stale_ms;	// one newer than now_ms too
}

// A station's callsign is ours, with any SSID (or none)
static bool mine(const char *call)
{
	size_t n = strlen(wx.own);
	return n != 0 && strncmp(call, wx.own, n) == 0 && (call[n] == '\0' || call[n] == '-');
}

void weather_aprs(const weather_report_t *r, uint32_t now_ms)
{
	if (r->temp_c10 == WEATHER_TEMP_NONE && r->baro_hpa10 == 0 && r->rh10 == WEATHER_U16_NONE)
		return;
	LOCK();
	// Its own slot when it is kept, else a free or stale one, else the oldest
	uint8_t at = WEATHER_APRS_MAX;
	for (uint8_t i = 0; i < WEATHER_APRS_MAX && at == WEATHER_APRS_MAX; i++) {
		if (wx.st[i].used && strcmp(wx.st[i].r.call, r->call) == 0)
			at = i;
	}
	for (uint8_t i = 0; i < WEATHER_APRS_MAX && at == WEATHER_APRS_MAX; i++) {
		if (!wx.st[i].used || !fresh(wx.st[i].ms, now_ms, WEATHER_APRS_STALE_MS))
			at = i;
	}
	if (at == WEATHER_APRS_MAX) {
		at = 0;
		for (uint8_t i = 1; i < WEATHER_APRS_MAX; i++) {
			if ((int32_t)(wx.st[i].ms - wx.st[at].ms) < 0)
				at = i;
		}
	}
	wx.st[at].r = *r;
	wx.st[at].r.call[WEATHER_CALL_LEN] = '\0';
	wx.st[at].ms = now_ms;
	wx.st[at].used = true;
	wx.serial++;
	UNLOCK();
}

bool weather_local(weather_t *out, uint32_t now_ms)
{
	LOCK();
	bool ok = wx.host && wx.valid && fresh(wx.w.ms, now_ms, WEATHER_STALE_MS);
	if (ok) {
		*out = wx.w;
	}
	UNLOCK();
	return ok;
}

bool weather_get(weather_t *out, uint32_t now_ms, const weather_here_t *here)
{
	if (weather_local(out, now_ms))
		return true;	// the instrument is where the radio is: no station is closer
	LOCK();
	int best = -1;
	uint32_t best_d = WEATHER_DIST_NONE;
	for (uint8_t i = 0; i < WEATHER_APRS_MAX && wx.aprs != WEATHER_APRS_OFF; i++) {
		const weather_report_t *r = &wx.st[i].r;
		if (!wx.st[i].used || !fresh(wx.st[i].ms, now_ms, WEATHER_APRS_STALE_MS) ||
		    (wx.aprs == WEATHER_APRS_MINE && !mine(r->call)))
			continue;
		uint32_t d = here != NULL && here->pos && r->pos ? aprs_distance_m(here->lat, here->lon, r->lat, r->lon) :
			     WEATHER_DIST_NONE;
		if ((d == WEATHER_DIST_NONE || d > WEATHER_APRS_RANGE_M) && !mine(r->call))
			continue;	// too far, or not known to be near: not the air here
		// The nearest; one of ours whose distance isn't known after any whose is, the newest of those first
		bool better = best < 0 || d < best_d ||
			      (d == best_d && (int32_t)(wx.st[i].ms - wx.st[best].ms) > 0);
		if (better) {
			best = i;
			best_d = d;
		}
	}
	if (best < 0) {
		UNLOCK();
		return false;
	}
	weather_report_t r = wx.st[best].r;
	uint32_t ms = wx.st[best].ms;
	UNLOCK();
	memset(out, 0, sizeof *out);
	out->temp_c10 = r.temp_c10;
	out->rh10 = r.rh10;
	out->dew_c10 = WEATHER_TEMP_NONE;
	out->wind_from = r.wind_from;
	out->wind_dms = r.wind_dms;
	out->ms = ms;
	out->from = WEATHER_FROM_APRS;
	memcpy(out->call, r.call, sizeof out->call);
	out->dist_m = best_d;
	out->bearing = best_d != WEATHER_DIST_NONE ? aprs_bearing_deg(here->lat, here->lon, r.lat, r.lon) :
		       WEATHER_U16_NONE;
	out->baro_hpa10 = r.baro_hpa10;
	// The pressure shown is the one at the radio: the station's sea level figure brought up to the
	// radio's height, else to the station's own
	int32_t alt = here != NULL && here->alt_m != WEATHER_ALT_NONE ? here->alt_m : r.alt_m;
	out->press_hpa10 = r.baro_hpa10 != 0 && alt != WEATHER_ALT_NONE ? weather_station(r.baro_hpa10, alt) : 0;
	return true;
}

uint32_t weather_serial(void)
{
	LOCK();
	uint32_t s = wx.serial;
	UNLOCK();
	return s;
}

// The standard atmosphere's pressure every 250 m from -500 m to 6000 m, Pa: 101325 (1 - 2.25577e-5 h)^5.25588.
// Between two, the line from one to the other less the curve's bow (from the second difference): within 1 Pa
static const uint32_t isa_pa[] = {
	107478, 104365, 101325, 98358, 95461, 92634, 89875, 87182, 84556, 81994, 79495, 77058, 74683, 72366, 70109,
	67908, 65764, 63675, 61640, 59658, 57728, 55849, 54020, 52239, 50507, 48821, 47181,
};

// The standard atmosphere's pressure at alt_m, Pa x 125000 (2 x 250 x 250), so nothing is rounded before a caller's
// last division
static int64_t isa_at(int32_t alt_m)
{
	const int32_t last = (int32_t)(sizeof(isa_pa) / sizeof(isa_pa[0])) - 1;
	int32_t a = alt_m < -500 ? -500 : alt_m > 250 * last - 500 ? 250 * last - 500 : alt_m;
	int32_t i = (a + 500) / 250, f = (a + 500) % 250;
	if (i >= last) {
		i = last - 1;
		f = 250;
	}
	int32_t j = i + 2 <= last ? i : i - 1;
	int64_t d2 = (int64_t)isa_pa[j] - 2 * (int64_t)isa_pa[j + 1] + (int64_t)isa_pa[j + 2];
	return (int64_t)isa_pa[i] * 125000 + ((int64_t)isa_pa[i + 1] - (int64_t)isa_pa[i]) * f * 500 -
	       d2 * f * (250 - f);
}

uint16_t weather_sea_level(uint16_t press_hpa10, int32_t alt_m)
{
	int64_t pa = isa_at(alt_m);
	uint64_t v = ((uint64_t)press_hpa10 * 101325u * 125000u + (uint64_t)pa / 2u) / (uint64_t)pa;
	return (uint16_t)(v > 0xFFFFu ? 0xFFFFu : v);
}

uint16_t weather_station(uint16_t baro_hpa10, int32_t alt_m)
{
	const uint64_t sea = 101325ull * 125000u;	// isa_at(0)
	uint64_t v = ((uint64_t)baro_hpa10 * (uint64_t)isa_at(alt_m) + sea / 2u) / sea;
	return (uint16_t)v;
}
