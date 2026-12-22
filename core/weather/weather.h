// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The air where the radio is (docs/spec/weather.md), from two sources. A weather instrument on the host port (a
// bridge, the Pi): an NMEA 0183 MDA sentence ("$WIMDA,...*hh", any talker) as a bare '$' line, the way a phone or PC
// feeds the position (core/aprs/aprs_host.c). And the weather reports of APRS stations the radio hears (core/aprs):
// the nearest few are kept. Readers take a reading only while it is fresh: the instrument's when it is taken and
// fresh (it is the closest station there is), else the nearest APRS station's that the settings take (any, or only
// our own callsign's). Home and the Weather screen show that; APRS puts
// only the instrument's in our beacons (weather_local). Built with CONFIG_WEATHER.
//
// The pressure is the station pressure, at the instrument or where the radio is: what an instrument measures.
// weather_sea_level reduces it for a report that wants the sea level's (APRS); an APRS station's sea level pressure
// comes back to the radio's height through weather_station.
//
// The host link and radio tasks write, the UI and radio tasks read: every call takes the lock set with
// weather_set_lock (short copies only).
#ifndef RFOUNDRY_WEATHER_H
#define RFOUNDRY_WEATHER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// A reading older than this doesn't count: an instrument sends every few seconds, and the air at a firing point
// changes little in a few minutes
#define WEATHER_STALE_MS	(10u * 60u * 1000u)

// An APRS station reports every 5 to 15 minutes; its report counts this long
#define WEATHER_APRS_STALE_MS	(30u * 60u * 1000u)
#define WEATHER_APRS_MAX	4u	// stations kept: the nearest, then the newest
// A station's air is the air here only near the radio: one counts within this distance, which needs both places
// known. Our own callsign's stations count wherever they are (a home station of ours)
#define WEATHER_APRS_RANGE_M	30000u
#define WEATHER_CALL_LEN	9u	// "ZL1ABC-13"

#define WEATHER_TEMP_NONE	INT16_MIN
#define WEATHER_U16_NONE	0xFFFFu
#define WEATHER_DIST_NONE	UINT32_MAX
#define WEATHER_ALT_NONE	INT32_MIN

// Where a reading came from
enum { WEATHER_FROM_HOST = 1, WEATHER_FROM_APRS = 2 };
// Which APRS stations' weather counts (the settings store's order: 0, an older record, takes any)
enum { WEATHER_APRS_ALL, WEATHER_APRS_MINE, WEATHER_APRS_OFF, WEATHER_APRS_COUNT };

typedef struct {
	int16_t temp_c10;	// air temperature, 0.1 C; WEATHER_TEMP_NONE unknown
	uint16_t press_hpa10;	// station pressure, 0.1 hPa; 0 unknown
	uint16_t rh10;		// relative humidity, 0.1 %; WEATHER_U16_NONE unknown
	int16_t dew_c10;	// dew point, 0.1 C; WEATHER_TEMP_NONE unknown
	uint16_t wind_from;	// where the wind comes from, degrees true 0..359; WEATHER_U16_NONE unknown
	uint16_t wind_dms;	// wind speed, 0.1 m/s; WEATHER_U16_NONE unknown
	uint32_t ms;		// when it arrived (the clock weather_nmea / weather_aprs was given)
	uint8_t from;		// WEATHER_FROM_*
	char call[WEATHER_CALL_LEN + 1];	// APRS: the station ("" from the instrument)
	uint32_t dist_m;	// APRS: how far it is from the radio; WEATHER_DIST_NONE unknown
	uint16_t bearing;	// APRS: which way, degrees 0..359; WEATHER_U16_NONE with the distance unknown
	uint16_t baro_hpa10;	// APRS: the sea level pressure it sent, 0.1 hPa; 0 unknown (and from the instrument)
} weather_t;

// An APRS station's weather report as heard (core/aprs)
typedef struct {
	char call[WEATHER_CALL_LEN + 1];	// with its SSID
	bool pos;
	int32_t lat, lon;	// 1e-7 degree: the report's, or the station's last position
	int32_t alt_m;		// the station's height when it gave one, WEATHER_ALT_NONE
	int16_t temp_c10;	// as weather_t
	uint16_t rh10;
	uint16_t baro_hpa10;	// sea level, 0.1 hPa; 0 unknown
	uint16_t wind_from, wind_dms;
} weather_report_t;

// Where the radio is now: the nearest station, and the pressure at the radio's height
typedef struct {
	bool pos;
	int32_t lat, lon;	// 1e-7 degree
	int32_t alt_m;		// WEATHER_ALT_NONE unknown
} weather_here_t;

void weather_set_lock(void (*lock)(void), void (*unlock)(void));
// Start-up: no reading; the instrument and any APRS station taken
void weather_init(void);
// What counts (the settings, through APRS's configuration): the instrument's readings; which APRS stations' (any, or
// only own_call's with any SSID: "ZL1ABC" takes ZL1ABC-13; "" takes none)
void weather_set_sources(bool host, uint8_t aprs, const char *own_call);
// A sentence from the host port ("$..*hh", trailing CR / LF allowed): true when it is a weather sentence (an MDA with a
// good checksum), which is then the reading if it holds a temperature or a pressure in range. False for anything else,
// which the caller hands on (a position)
bool weather_nmea(const char *s, size_t n, uint32_t now_ms);
// An APRS station's weather report heard: kept with the nearest stations' (the newest when their places aren't known)
void weather_aprs(const weather_report_t *r, uint32_t now_ms);
// The instrument's reading, when it is taken and under WEATHER_STALE_MS old: what our APRS beacons may send
bool weather_local(weather_t *out, uint32_t now_ms);
// The reading to use, from the source closest to the radio: the instrument's (weather_local), else the nearest fresh
// APRS station's that counts (within WEATHER_APRS_RANGE_M, or ours), its pressure at here's height (at the station's
// when here's isn't known; 0 when neither is). here NULL: not known where the radio is
bool weather_get(weather_t *out, uint32_t now_ms, const weather_here_t *here);
// Moves with every reading taken: a reader that works something out from it does it again when this changes
uint32_t weather_serial(void);
// Station pressure reduced to sea level through the standard atmosphere at alt_m (0.1 hPa): what weather reports
// give. alt_m from -500 to 6000 m (outside, the nearest end)
uint16_t weather_sea_level(uint16_t press_hpa10, int32_t alt_m);
// The other way: a sea level pressure (0.1 hPa) as the station pressure at alt_m
uint16_t weather_station(uint16_t baro_hpa10, int32_t alt_m);

#endif
