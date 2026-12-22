// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// A radio's debug link for a navigation copy, on standard input and output (a pipe, or a pseudo-terminal that a
// copier opens as its serial port): the real navigation core on simulated NOR, with a walked track of three segments,
// waypoints and a course, answering PING, VERSION and NAV (core/debuglink/debuglink_nav.c) through the real frame
// parser. Bytes outside a debug frame are lines for the radio's other protocols, as on the host port: a "$SIM,walk,N"
// line walks N seconds more after a minute's gap (new points for a copy that carries on), "$SIM,clear" clears the
// track, and every other line is counted and shown on standard error (a weather sentence a bridge sends between its
// requests). The housekeeping task's pass comes every 100 ms while it waits, as on the radio (a delete by time is
// done there: NAV FORGET).
//
//     navSim [seconds walked before the copy starts, default 1200]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <time.h>
#include <math.h>
#include "board.h"
#include "navigate/navigate.h"
#include "navigate/nav_geo.h"
#include "storage/storage.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/dl_frame.h"
#include "sim_flash.h"

void storage_lock(void) { }
void storage_unlock(void) { }
void storage_quick_lock(void) { }
void storage_quick_unlock(void) { }

static uint32_t now = 1000;
uint32_t hal_millis(void) { return now; }

// 40 sectors: 8 of the area's own, the APRS log's 4, 28 of track (27 x 255 points held)
#define NAV_ADDR	0x10000u
#define NAV_SECTORS	40u
static const hal_flash_map_t map = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0, .openfw_flash = 0x08000u, .openfw_end = 0x10000u,
	.navigate_addr = NAV_ADDR, .navigate_size = NAV_SECTORS * 4096u,
};
static band_t sim_band = { .lo_hz = 10000000u, .hi_hz = 999999999u, .tx = true };
const board_t board = { .name = "nav-sim", .bands = &sim_band, .band_count = 1u, .flash = &sim_flash };

// Hakarimata: from the Ngaruawahia end up the ridge, the time 2026-12-05 21:00 UTC (a Sunday morning)
#define LAT0	-376690000
#define LON0	1751440000
#define T0	(850000000u + 1u)
static double east, north;	// meters from the start
static uint32_t t_s = T0;

static void fix(uint16_t kmh)
{
	nav_fix_t f;
	nav_move(LAT0, LON0, (int32_t)(east * 10.0), (int32_t)(north * 10.0), &f.lat, &f.lon);
	f.alt_m = (int16_t)(20.0 + 350.0 * sin(3.14159 * (north < 0 ? 0 : north > 4000 ? 4000 : north) / 4000.0));
	f.speed_kmh = kmh;
	f.course = kmh == 0 ? NAV_COURSE_NONE : 30;
	f.time = t_s++;
	f.hdop10 = 9;
	f.sats = 9;
	f.mode = 3;
	now += 1000u;
	navigate_fix(&f, now);
	navigate_poll(now);
}

// The lock (standing 11 s), then a walk at 1.2 m/s winding along the ridge, north over the top and down again: a
// point every 15 m
static void walk(uint32_t seconds)
{
	for (int i = 0; i < 11; i++)
		fix(0);
	for (uint32_t s = 0; s < seconds; s++) {
		double h = 0.7 * sin((double)t_s / 140.0) + 0.3 * sin((double)t_s / 37.0);
		east += 1.2 * sin(h);
		north += 1.2 * cos(h);
		fix(4);
	}
}

static void gap(void)
{
	for (int i = 0; i < 61; i++) {
		now += 1000u;
		t_s++;
		navigate_fix(NULL, now);
		navigate_poll(now);
	}
}

static void mark(const char *name, uint8_t symbol)
{
	int32_t lat, lon;
	nav_move(LAT0, LON0, (int32_t)(east * 10.0), (int32_t)(north * 10.0), &lat, &lon);
	(void)navigate_mark_sym(false, lat, lon, name, symbol);
	navigate_poll(now);
}

static size_t handler(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	switch (cmd) {
	case DL_CMD_PING:
		out[0] = DL_ST_OK;
		memcpy(out + 1, req, len);
		return 1u + len;
	case DL_CMD_VERSION: {
		static const char v[] = "fw=nav-sim\nboard=sim\nproto=1\nfeatures=NAVIGATE,NAV_FORGET,DEBUGLINK\n";
		out[0] = DL_ST_OK;
		memcpy(out + 1, v, sizeof v - 1u);
		return sizeof v;
	}
	case DL_CMD_NAV:
		return debuglink_cmd_nav(req, len, out, cap);
	default:
		out[0] = DL_ST_UNKNOWN_CMD;
		return 1;
	}
}

static void put(const uint8_t *buf, size_t len)
{
	if (write(1, buf, len) != (ssize_t)len)
		exit(1);
}

static char line[200];
static size_t line_len;
static unsigned lines;

static void line_byte(uint8_t b)
{
	if (b != '\r' && b != '\n') {
		if (line_len < sizeof line - 1u)
			line[line_len++] = (char)b;
		return;
	}
	if (line_len == 0)
		return;
	line[line_len] = '\0';
	line_len = 0;
	unsigned n;
	if (sscanf(line, "$SIM,walk,%u", &n) == 1) {
		gap();	// later the same day: a new segment
		walk(n);
	} else if (strcmp(line, "$SIM,clear") == 0) {
		navigate_track_clear();
		navigate_poll(now);
	} else {
		lines++;
		fprintf(stderr, "navSim: line %u: %s\n", lines, line);
	}
}

int main(int argc, char **argv)
{
	uint32_t first = argc > 1 ? (uint32_t)atoi(argv[1]) : 1200u;
	sim_flash_create(NAV_ADDR + NAV_SECTORS * 4096u, &map);
	if (!storage_init() || !navigate_init(now))
		return 1;
	walk(first / 2u);
	mark("CARPARK", NAV_SYM_NONE);
	gap();
	walk(first / 4u);
	mark("LOOKOUT", NAV_SYM_NONE);
	mark("TRIG", 1u);	// a symbol byte another firmware stored: kept and copied as it is
	gap();
	walk(first / 4u);
	mark("SUMMIT & 1", NAV_SYM_NONE);
	nav_course_t c;
	memset(&c, 0, sizeof c);
	snprintf(c.name, sizeof c.name, "RIDGE");
	c.count = 3;
	c.points[0] = 1;
	c.points[1] = 2;
	c.points[2] = 4;
	(void)navigate_course_save(&c);
	navigate_poll(now);
	nav_view_t v;
	navigate_view(&v);
	fprintf(stderr, "navSim: ready, %u track points, %u waypoints\n", (unsigned)v.points, (unsigned)v.wpt_count);

	static dl_parser_t p;
	static uint8_t reply[DL_HDR + DL_REPLY_MAX + 2u];
	dl_parser_init(&p);
	uint8_t buf[256];
	for (;;) {
		struct pollfd pf = { 0, POLLIN, 0 };
		if (poll(&pf, 1, 50) < 0)
			return 1;
		now += 50u;	// the radio's clock runs while it waits (a half-sent frame times out)
		if (now % 100u == 0)
			navigate_poll(now);
		if (!(pf.revents & (POLLIN | POLLHUP)))
			continue;
		ssize_t n = read(0, buf, sizeof buf);
		if (n <= 0)
			break;
		// As the host link takes a chunk (docs/spec/debuglink.md 1): a frame may begin where a request may, at the
		// chunk's start outside a '$' line or right after a frame; once bytes went to the line, the rest of the chunk
		// follows them (a frame sent in the same breath as a line is lost, so a copier leaves a gap)
		size_t i = 0;
		bool rest_to_line = false, may_begin = line_len == 0;
		while (i < (size_t)n) {
			size_t took = 0;
			if (!rest_to_line && (dl_parser_in_frame(&p, now) || (may_begin && buf[i] == DL_SOF1)))
				took = dl_parser_feed(&p, buf + i, (size_t)n - i, now, handler, put, reply);
			if (took == 0) {
				line_byte(buf[i]);
				rest_to_line = true;
				took = 1;
			} else {
				may_begin = !dl_parser_in_frame(&p, now);
			}
			i += took;
		}
	}
	fprintf(stderr, "navSim: %u lines, %u frames\n", lines, (unsigned)p.frames);
	sim_flash_free();
	return 0;
}
