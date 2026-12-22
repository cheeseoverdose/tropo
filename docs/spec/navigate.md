<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->

# Navigation

Basic handheld GPS navigation in the style of the older outdoor receivers and GPS watches: a plot with the track log,
the waypoints, courses through them and the way to a target, a trip computer with the day's sunrise and sunset, and an
elevation profile. `CONFIG_NAVIGATE` ([build configuration](../build-config.md)), on by default with `CONFIG_GPS`.
Which radios have it: [feature matrix](../feature-matrix.md). The plot is blank unless the image carries a basemap
(`CONFIG_NAV_BASEMAP`, [section 7](#7-basemap)): one region's sea and lakes, rivers, roads, tramping tracks, towns,
peaks and huts under it. With a height file in the data flash (`CONFIG_NAV_TOPO`, [section
9](#9-contour-lines)) it also has the ground's contour lines.

| Part | Files |
|---|---|
| Geometry and the sun (integer, no libm) | `core/navigate/nav_geo.c` |
| Track log, waypoints, courses, targets, trip computer, the flash area | `core/navigate/navigate.c`, `navigate.h` |
| Fixes from the position service, once a second, with their quality (HDOP, satellites used, 2D or 3D) | `core/navigate/navigate_glue.c` |
| Screens | `core/ui/ui_navigate.c`, through `ui_svc_nav_*` (`core/ui/ui_svc_nav.c`) |
| New Zealand's clock and map grid (`CONFIG_NAV_NZ`, [section 8](#8-new-zealands-clock-and-grid)) | `core/navigate/nav_nz.c`, `nav_nz.h` |
| Basemap: reader, data, generator | `core/navigate/basemap.c`, `basemap.h`, `basemap_data.c` (generated); `tools/gen_basemap.py`, `tools/fetch_basemap_data.py`, the Map data workflow |
| Contour lines (`CONFIG_NAV_TOPO`, [section 9](#9-contour-lines)): the height file's reader, the code both ends share, the encoder and the tools | `core/navigate/topo.c`, `topo.h`, `topo_code.h`; `tests/host/topo_enc.c`, `topoTool.c`; `tools/gen_topo.py`, `tools/topo_write.py`, `tools/topo_loader/` (the loader as a web page) |
| Tests | `tests/host/navigateTest.c`, `tests/host/basemapTest.c`, `tests/host/topoTest.c`, `tests/host/topoWriteClientTest.py`, `tests/host/topoLoaderTest.mjs`, the `Nav` flows of `tests/host/uiFlowTest.c` |

## 1. Geometry

Positions are degrees times 10^7 (`position_gps_t`). Distances and bearings use a local flat earth: north
111 195 m a degree, east that times the cosine of the latitude (a table of cosines in 1/16384, one a degree,
interpolated). Longitude differences wrap at 180 degrees. Error: under 0.5 % up to 100 km, which is the plot's
largest scale. Bearings are whole degrees from an arctangent table.

### 1.1 The sun

`nav_sun_times` works out sunrise and sunset with NOAA's sunrise equation (the mean anomaly, the equation of the center,
the ecliptic longitude, solar noon, the declination and the hour angle for the sun's center 0.833 degrees below the
horizon) in integers: angles in 10^-4 degree, sines and cosines interpolated from the cosine table, the arccosine by
bisection. It gives the day whose mean solar noon at the place is nearest to the time passed in; the trip page passes
the clock's noon when the clock has a time zone (the one set in Settings, or the build's own: section 8), else the
time now. The host test checks it against the same
equation in double precision (within 5 s over five years at latitudes to 60 degrees) and against published times
(within 3 min). Inside the polar circles it says when the sun stays up or down all day.

## 2. The flash area

A board gives the area in its flash map (`hal_flash_map_t.navigate_addr`, `navigate_size`, whole 4 KB sectors, at
least 12). It sits above `openfw_end`, so the CPS and the DMR ID database never write it, and `storage_staging_size`
keeps update staging off it. Without it (`navigate_size` 0) the pages show "No navigation storage" and nothing else
changes.

| Sectors | Content |
|---|---|
| 0 | Header: `TNV1`, layout version 1, sector count, CRC-32. Missing or wrong: sectors 0 to 7 are erased and a header written (the first start) |
| 1 | State log: 128-byte records (`TNS2`, 2.4), CRC-32 last. The newest good one counts. A full sector is erased and the log starts again. The first build's 64-byte `TNST` records are not read: the settings start at their defaults once |
| 2-5 | Waypoints: 512 slots of 32 bytes |
| 6-7 | Courses: 64 slots of 128 bytes |
| 8 to the APRS log | Track ring: each sector a 16-byte header (`TTRK`, the sector's sequence and its complement; byte 12 is written to `0x00` once every point in the sector is deleted, [4.1](#41-deleting-in-bulk)) and 255 points |
| The last eighth of the rest (up to 32; none under 2) | APRS log (2.5): other stations' positions, heard direct or through digipeaters |

Nothing is erased in a write the UI waits for: the UI queues the request and the housekeeping task does the work on
its next pass (100 ms).

### 2.1 Waypoint slot (32 bytes)

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | State: `0xFF` empty, `0xA5` used, `0x00` deleted. Programmed last |
| 1 | 1 | Symbol: `0xFF` none. This firmware sets no other and draws every waypoint alike; a value found (from the firmware this grew from) is kept as it is and copied with the waypoint |
| 2 | 2 | Number, 1 to 999 |
| 4 | 12 | Name, NUL padded (10 characters shown) |
| 16 | 4 | Latitude, 10^-7 degrees |
| 20 | 4 | Longitude |
| 24 | 2 | Altitude in meters (`INT16_MIN`: none) |
| 26 | 2 | Check: the sum of bytes 1 to 25 and 28 to 31, XOR `0xA55A` |
| 28 | 4 | Time, seconds since 2000-01-01 UTC |

A delete programs the state byte to `0x00`. A rename writes the new record to a free slot, then deletes the old one.
When no slot is free, the sector with the most deleted slots is rewritten through the storage journal
(`storage_sector_write`), so a power cut leaves the old sector or the new one. A deleted waypoint first leaves every
course (2.3): numbers are given again, and the next new waypoint must not join a course by its number.

### 2.2 Track point (16 bytes)

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Latitude |
| 4 | 4 | Longitude |
| 8 | 4 | Time |
| 12 | 2 | Altitude |
| 14 | 1 | Flags: `0x7E`, bit 0 set on the first point of a segment. `0x00`: deleted ([4.1](#41-deleting-in-bulk)) |
| 15 | 1 | Check: `0x5A` plus bytes 0 to 14 |

A slot is a point when its flags are those and its check matches; any other is passed by (not written yet, torn by a
power cut, deleted).

A point's place is its sector's sequence (the sector header's) and its slot. Sectors are opened in sequence and filled
slot by slot, and a clear or a trim moves the track's start on to a later sequence, so a point logged later always has
a later place: `navigate_track_after` reads the points after one, oldest first, and the debug link copies the track
that way ([debuglink.md](debuglink.md) 3.31). `navigate_track_ends` gives the oldest slot's place and the newest's. A
deleted point's slot keeps its place, and `navigate_track_after` says the place of the last slot it passed, so a copy
never goes over deleted slots twice.

Both readers (`navigate_track_each`, newest first, for the screens; `navigate_track_after`) give a point as a
segment's first when the slot before it holds no point: no line is drawn across what was deleted. A sector whose
header says every point in it is deleted is passed by without reading its slots.

### 2.3 Course slot (128 bytes)

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | State, as a waypoint's. Programmed last |
| 1 | 1 | Waypoints in it, 0 to 50 |
| 2 | 2 | Number, 1 to 99 |
| 4 | 12 | Name, NUL padded (10 characters shown) |
| 16 | 2 | Check: the sum of bytes 1 to 15 and 18 to 127, XOR `0x5AA5` |
| 18 | 100 | Waypoint numbers, start to end |
| 118 | 10 | `0xFF` |

A course holds waypoint numbers, so a renamed waypoint shows its new name and a moved one its new place. Edits write the
whole course to a free slot, then delete the old one; a full area is compacted as the waypoints are. Courses are read
and written a few bytes at a time, never as one 128-byte buffer: the UI reads them on its small stack.

### 2.4 State record (128 bytes)

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `TNS2` |
| 4 | 4 | Sequence |
| 8 | 1 | Flags: bit 0 written 0 and not read (the track log is on at every start; an older build wrote its own state), 1 magnetic north, 2 Track up, 3 course reversed, 4 the end reached |
| 9 | 1 | Map scale, 0 to 11, 12 Auto zoom |
| 10 | 1 | Target kind: none, waypoint, point, course, TracBack |
| 11 | 1 | Magnetic variation, degrees east (west negative) |
| 12 | 2 | Target number (a waypoint's or a course's) |
| 14 | 12 | Target name (the point gone to) |
| 26 | 8 | Its latitude and longitude |
| 34 | 16 | Odometer, moving and stopped seconds, maximum speed |
| 48 | 4 | Highest and lowest altitude |
| 52 | 4 | The track's first sector sequence (Clear track) |
| 56 | 1 | Time zone, quarter hours from UTC (127: not set; in a `CONFIG_NAV_NZ` build that is New Zealand's own clock, section 8) |
| 57 | 1 | The course point gone to |
| 58 | 2 | Its altitude |
| 60 | 8 | Ascent and descent, meters |
| 68 | 6 | TracBack: the track point gone to (sector sequence, slot) |
| 74 | 4 | The way on from it to the end, meters |
| 78 | 12 | The course's name |
| 90 | 1 | The track log's spacing, meters (5 to 50; 0xFF in a record from before it: 15) |
| 91 | 1 | The map's panning speed, 1 to 10 (another value, in a record from before it: 4) |
| 92 | 4 | The APRS log's first sector sequence (its Delete; `0xFFFFFFFF` in a record from before it: 0) |
| 96 | 1 | APRS stations: 1 on (0, or `0xFF` from before it: off) |
| 97 | 1 | APRS range, tens of km: 1 to 25 (another value, in a record from before it: 1) |
| 98 | 1 | APRS heard: 1 Simplex (0, or `0xFF` from before it: All) |
| 99 | 1 | Old APRS tracks: 1 on (0, or `0xFF` from before it: off) |
| 100 | 1 | Not used (the firmware this grew from kept a setting here): left as found |
| 101 | 1 | Contour lines: 1 off (0, or `0xFF` from before it: on) |
| 102 | 1 | Map names: 1 off (0, or `0xFF` from before it: on) |
| 124 | 4 | CRC-32 of bytes 0 to 123 |

A sector header is `TTRK`, the sequence number and its complement. The newest sector has the highest sequence. When the
current sector is full the next one is erased and gets the next sequence, so the ring always holds every sector but
one in full. Clearing the track raises the starting sequence (in the state log) above the current one: the old points
stay in the flash but are never read again, and nothing is erased until the ring reaches them.

### 2.5 APRS log

Other stations' positions heard on APRS, apart from the track: a ring as the track's in the area's last
sectors, an eighth of what the track would have (31 sectors of a 1 MB area: 5 100 positions held). An area from
before it keeps its header and waypoints; the track loses the points that were in those sectors. Each sector: `TAPR`,
the sequence and its complement (16 bytes), then 170 positions of 24 bytes:

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | Latitude, longitude, 10^-7 degrees |
| 8 | 4 | When it was heard, as a track point's time |
| 12 | 9 | The callsign with its SSID, NUL padded |
| 21 | 1 | `0x7E` heard direct, `0x7D` through a digipeater (a log from before these has only `0x7E`) |
| 22 | 1 | The course it sent, in 2 degree steps (0-179); `0xFF` none |
| 23 | 1 | Check: `0x5A` plus bytes 0 to 22 |

The APRS receiver (`aprs_set_heard_hook`, [aprs.md](aprs.md)) calls `navigate_aprs_heard` with a station's position
heard on FM, direct (no digipeater marked as used in its path) or through digipeaters, never an iGate's third-party
packet or DMR. It does so when the position moved, when it came direct where it had come only through a digipeater,
or 10 minutes after the station's last one. With APRS stations on, a clock (a fix that carried the time, since
start-up) and the station no more than 250 km (the most APRS range can be) from where the radio was at its last fix,
the position is queued (two at most) and the housekeeping task logs it with the time now and how it came. The log is
kept as the track is: when full, the oldest sector is written over. `navigate_aprs_each` reads it back newest first,
back to a time (the map's last day) or all of it; `navigate_aprs_clear` starts it after the newest, as Clear track
does. Which positions are shown is the screens' choice (section 5), from the settings: the log keeps both kinds, so
a change applies to what it holds.

## 3. Track log and trip computer

A fix is used when it is new (its UTC time moved) and no older than 5 s.

| Rule | Value |
|---|---|
| Recording | on at every start (`navigate_init`). `navigate_set_log` turns it on or off and saves nothing: no flash write |
| The GPS lock (`nav_view_t.gps_lock`) | what recording waits for: 10 s of good fixes running (3D, 5 satellites or more, HDOP 2.5 or less), or 60 s of 3D fixes running whatever their HDOP and satellites (under bush the numbers may never get good). A first fix after a cold start can sit tens of meters out. A 2D fix ends both runs, a poll with no fix too; a quality the receiver doesn't give (`nav_fix_t.hdop10`, `sats`, `mode` 0) counts as good. The lock lasts until the fix is stale (5 s), then the runs start again. Its state is not saved |
| A point is logged | while recording on the lock, the spacing set (Track spacing: 5 to 50 m in steps of 5, 15 by default) or more from the last one, and 2 s or more after it. Under the GPS's wander (a few meters) a close spacing also logs points standing still |
| New segment | the first point after start-up or after 60 s without a fix |
| Moving | the GPS speed is 1 km/h or more |
| Odometer | advances in steps of 3 m while moving and 10 m standing, so GPS wander adds nothing |
| Ascent and descent | from the altitude smoothed (a quarter of each change a fix), counted once it has moved 10 m from where the last count left it: a GPS altitude wanders a few meters standing still |
| Time between fixes | counted up to 5 s |
| Saved | settings and target 2 s after a change, the trip computer every 10 minutes and at power off |

## 4. Waypoints and targets

`navigate_mark` stores the current position under the next free number (its name `001` when none is given);
`navigate_mark_at` stores a point (the map's crosshair) and needs no fix. The target survives a restart. It is one of:

| Target | Point gone to | The end |
|---|---|---|
| Waypoint | the waypoint (it follows renames and goes with a delete) | |
| Point | Back to start (the oldest point of the track, straight) or the map's crosshair | |
| Course | its waypoints in turn, from the start or from the end (reverse); a deleted one is left out | the last point reached |
| TracBack | back along the track, point by point, to its oldest | the oldest point reached |

A course moves on to its next point when the radio comes within 40 m of the one gone to, or passes it within 120 m and
is then nearer the next point than the point gone to is. The housekeeping task keeps the course's points (their places
and the way from each to the end) in RAM while it is followed, and builds them again after a change to the course or
to a waypoint, and after a restart.

TracBack starts from the newest track point at least 60 m from the radio (the oldest when none is that far) and goes
to the next one back at least 60 m on each time the radio comes within 30 m. The way on to the end is the track's
length from the point gone to back to its oldest point: measured 2048 points a pass of the housekeeping task, so a
long track costs no long pause, and unknown (shown as `--`) until then.

A course's next point and its end, and the end of TracBack, are told wherever the radio is: a toast and a beep.

### 4.1 Deleting in bulk

Queued for the housekeeping task as the other requests are, each false without the area or while the same one waits:

| Request | Does |
|---|---|
| `navigate_course_clear` | Every course: their two sectors erased |
| `navigate_wpt_clear` | Every waypoint and every course (a course is a list of them): the course sectors erased first, then the waypoint sectors, so a cut in between leaves waypoints in no course. The numbers start again at 1; a waypoint or course gone to stops |
| `navigate_track_clear` | The track ([2.4](#24-state-record-128-bytes)) |
| `navigate_wpt_trim` | The `NAV_TRIM_WPTS` (50) oldest waypoints by the time they were marked, then by number, each as a delete |
| `navigate_track_trim` | The oldest quarter of the track's sectors (at least one, never the one being filled): the track starts further on, as a clear starts it after the newest. TracBack on that part ends at its next step |
| `navigate_track_forget(from, to)` (`CONFIG_NAV_FORGET`) | The track's points with a time from `from` up to, not including, `to`: a day of it, from the host port ([debuglink.md](debuglink.md) 3.31), where a copy's owner deleted that day. Up to 4 wait (`NAV_FORGET_MAX`); false for a span of nothing, while 4 wait, and after a failed write. Below |
| `navigate_aprs_trim` | The oldest quarter of the APRS log's sectors, as the track's |
| `navigate_aprs_clear` | The whole APRS log (2.5) |

A delete by time goes through the track from its oldest sector to the one being filled, 8 sectors a pass of the
housekeeping task, and a pass ends after a sector it wrote in:

| Step | Does |
|---|---|
| A point in the span | Its flags byte is written to `0x00` (one byte: a power cut leaves the point whole or deleted, and no state of the slot after that reads as a point), then the slot is written over with zeros, slots next to each other in one write |
| A sector left without a point (not the one being filled) | Byte 12 of its header is written to `0x00`: readers pass it by |
| At the end | The track starts after the oldest sectors left without a point, as a trim moves it (2.4): their room is free again. A track left without any point is cleared. The view's `serial` moves, so the map draws again |

The other slots of the track stay where they are, with their places, and count as used until the ring comes round to
them: `nav_view_t.points` and the Memory page count slots. `navigate_track_forgets` gives the deletes waiting or
running and how many are done since start-up. A restart forgets the ones waiting; asked again, a delete goes on where
the points are still there. A failed write ends them (`NAV_ERR_STORE`).

## 5. Screens

| Screen | Content | Keys |
|---|---|---|
| `nav` | Pages Map, Pointer, Trip, Elevation, and APRS with APRS stations on | Left / Right or the knob: page; Up / Down: zoom on the map, else page; OK: mark; long OK: name, then mark; #: menu; on the map 2 4 6 8: move it, 5: back on the radio, 7 / 9: the panning speed down / up |
| `nav-menu` | Record tracks (Yes, No; Yes at every start; focused when it opens), Waypoints, Courses, Mark waypoint, TracBack, Back to start, Stop navigation, Clear track, Reset trip, Settings, Satellites (no digit) | digits or OK |
| `nav-wpts` | The 50 nearest waypoints (newest first without a fix) with distance and bearing | OK: go to; #: the waypoint's page |
| `nav-wpt` | Go to, Rename, Delete, and its distance, latitude, longitude, altitude | digits or OK |
| `nav-courses` | New course, then the courses by number with their waypoint counts | OK: follow; #: the course's page |
| `nav-course` | Follow, Follow in reverse, Add waypoint, Rename, Delete, then its waypoints in order with the way from the one before | digits or OK; OK on a waypoint: its actions |
| `nav-course-pt` | Move up, Move down, Take out of the course, Go to | digits or OK |
| `nav-pick` | The waypoints, nearest first, to add one to the course | OK: add it at the end |
| `nav-settings` | North (true, magnetic), Magnetic variation, Map up (north, track), Auto zoom, Time zone (`Not set` at first; `NZ time` in a `CONFIG_NAV_NZ` build, section 8), Track spacing, APRS stations (on, off; dimmed in an area with no room for the log), APRS heard (All, Simplex), APRS range (10 to 100 km in steps of 10, then 150, 200 and 250 km; 10 at first), Old APRS tracks (off: the last day's; on: every position logged). The last three are dimmed, and refused with "APRS stations off", while APRS stations is off. With `CONFIG_NAV_BASEMAP`, Map names (on, off: the basemap's towns', peaks' and huts' names, 7.4). With `CONFIG_NAV_TOPO`, Contour lines (on, off; `Not loaded`, dimmed and refused with "No height map in this radio", while the flash holds no height file), the last row | OK: change; on the variation, the time zone, the spacing and the range Up / Down change and OK ends |
| `nav-memory` | Settings > My radio > Memory: what is free (waypoints and courses left, the track's free share and about how far it logs at its spacing), and the APRS log's free share; then Delete waypoints (the courses go too), Delete courses, Delete track, Delete APRS tracks | digits or OK: each asks first |
| `nav-full` | The alert when nearly full: the track log or the APRS log at 99% of what it holds, or 495 of the 500 waypoints. Do not delete (first), a dim line under it with what that leaves (the track writes over its oldest points; marking stops at 500), Delete old track (`navigate_track_trim`), Delete old waypoints (`navigate_wpt_trim`), Delete old APRS (`navigate_aprs_trim`), Delete all (asks first; the APRS log too) | digits or OK; Back: do not delete |
| `nav-confirm` | Yes / No for Clear track, Reset trip, Delete, and Memory's and the alert's deletes; No is first | |

The map is centered on the radio (else the end of the track, else the target), north up or, with Track up, turned so the
way the radio goes (or last went) is up; a needle shows north. It has 12 scales from 20 m to 100 km for the 64-pixel
scale bar; Auto zoom picks the closest one that has the point gone to on the plot (the default with no target), and Up /
Down leave it for a scale of their own. It draws the newest 2048 track points from the flash on every frame, waypoints
as squares with their names (right, left, above or below the square; a name is left out where it would cover another
text, the radio or the crosshair), a course's points joined, a dashed line to the point gone to, and the radio as an
arrow along its course (a dot and ring standing still). With a basemap, its layers are under all of that ([section
7.4](#74-drawing)), and with a height file the contour lines are between its water and its lines ([section
9.4](#94-drawing)). 2 4 6 8 move the map north, west, east and south a step of the panning speed, north up, with a
crosshair at its center. 7 and 9 set the speed, one of ten: 1, 2, 3, 4, 6, 8, 12, 16, 24 or 32 eighths of the scale bar
(4, half the bar, at first: 250 m at the 500 m scale), shown a moment with the step at the scale drawn ("Pan speed 5/10,
375 m") and kept with the settings (2.4). The header gives the crosshair's distance and bearing from the radio (`--`
without a fix) and its coordinates. OK goes to it, a long OK marks a waypoint there. Only 5 puts the map back on the
radio: another page, the menu, Back and any other screen leave it where it was moved (in RAM: a restart centers it), and
coming back to it shows "5 to recenter" for a moment. Other digits do nothing on the pages.

Another screen can open the heard map on a place it shows (`ui_navigate_show`): a heard station's **Show on map**
([aprs.md](aprs.md), Stations heard). The heard map is a `nav` screen of its own over that screen, titled Heard (as the
screens it came from) and on its Map page, as if panned there: the crosshair on the place, north up, the scale as it
was, and the place's name beside the crosshair where there is room (right, left, above, then below; kept before any
other name is placed) and at the start of the header line where the line still fits (a narrow one drops the name before
cutting the distance). OK goes to it and a long OK marks a waypoint there, both under its name; 2 4 6 8 move off it (the
name goes), 5 puts the map back on the radio (still the heard map), Back returns to the screen it came from. It is the
only map with the other stations heard on APRS (below); the station's own callsign is left off them while the crosshair
names it. The navigation map's page and place wait under it: the next navigation map on top (Back down to one, or one
opened from the menu) has them as they were, with "5 to recenter" if it was moved.

Tools > APRS > APRS map opens the same heard map by itself (`ui_navigate_show_heard`): on the radio, not panned, or,
with no center of its own (no fix, track or target), on the station heard last that sent a position. On the heard
map 3 puts the crosshair on the next station in APRS's heard list that sent a position, its callsign beside, and 1 on
the one before, round and round, newest first (`heard_step`); with none, a toast says so. The station picked is then
the place OK goes to and a long OK marks, as from its page.

With nothing of the stations in the log (APRS stations off, or no clock yet to log by), the heard map draws those in
APRS's own heard list instead, each where its last position put it: an arrow along its course when it moves, else a
dot, and its callsign beside it (right, else left) where no other name is.

With APRS stations on (2.5), the heard map draws the last day of the log (all of it with Old APRS tracks); the
navigation map never does, so its waypoints and the land stay clear. Each station's
positions joined newest to oldest in their own color under the waypoints, and over them an arrow at its newest the way
it goes (the course it sent, else from its position before that one; a dot with neither) and its callsign beside it:
right, left, above, below or at a corner, else right, left, above or below 10 pixels further out (beside the radio's
marker or in a crowd), where no other name is, on a plate of the background a pixel wider each side so the lines under
it don't run through it. They go down in an order that doesn't follow who was heard last, so a crowd's names stay put
when one of them is heard again: the callsigns placed on the last map first, in the order they went and each where it
was if that is still free, then the rest by callsign (`aprs_names`); the arrows go down by callsign, the first on top.
Up to the 1 km scale the waypoints' names are placed first (there is room for both); from 2 km out, where the waypoints
crowd round the radio, the callsigns go first and the waypoints' names give way, so each station keeps its callsign
zoomed out. The basemap's names always come after. With APRS heard on Simplex, positions that came through a digipeater
are left out as if never logged. A station is shown by its newest position left: when that is within APRS range of where
the radio was at its last fix, the station is shown with all its positions; else it is left out, its older positions in
range with it (they would show it where it no longer is). Up to 16 stations are shown, the newest heard first; the
stations met in the log, newest first, are told apart by a 16-bit hash of the callsign, and once 48 have been left out
no other is taken. The APRS page lists those shown, newest heard first: an arrow to each (with the way the radio goes up
while it moves, as the pointer's, else north up; the line above says which), the callsign and the distance, dim when
heard more than 15 minutes ago; "No stations in range yet" when there are none.

The radio has no compass: the pointer's arrow is the bearing to the target less the course over ground, so it needs
movement. Standing still the page shows the bearing in degrees. "Arrived" within 20 m. Time to go uses the speed made
good toward the target (speed times the cosine of the angle off it); under 0.5 km/h it is not shown. On a course or
TracBack two more fields: the way to the end (to the point gone to, then on from it) and the time to the end at the
speed over the ground. With magnetic north set, bearings and headings are shown from it (`313°M`): the true bearing
less the variation entered.

The trip page has the speed, the odometer, the moving and stopped times, the averages, the maximum speed, the daylight
left (till sunset; before sunrise the whole day's) and the day's sunrise and sunset where the radio is: on the clock
when it has a time zone (`nav_zone_q`: the one set, or New Zealand's own in a `CONFIG_NAV_NZ` build), else from now
(`in 2:15`, `1:54 ago`). The clock runs on from the last fix.

The elevation page draws the heights over the way: the track's newest 2048 points with the newest at the right, or
while a course is followed its points from its start (when two of them have a height) with the radio where it has
come to. The height range is at least 40 m. Under it: the altitude, the ascent, the descent and the highest altitude.
Displays too small for the plot show the numbers alone.

Tools > Navigation, on 9 (OK 6 9 from Home), opens the pages. Satellite then has Tools' 0, and a zone or channel share
offered has it only in a build without satellite (else the offer waits last, without a number). OK on the GPS page (Tools > Position) puts the navigation pages in its place at the same depth, and
Satellites in their menu goes back. The menu's choices and a waypoint's actions replace the screen they come from, and a course's
page stands in place of the list of courses (Back there puts the list back), so the stack never gets more than two
levels above the pages. Two side key functions: Mark waypoint and Map (the map; on the pages, the next page).

The nearly full alert (`nav-full`) comes over what is open, with a beep, when the track log or the APRS log reaches 99%
of what it holds or the waypoints 495 of 500: once a power-on for each, and again only after it went under. It waits while the UI
is more than three levels deep. The track never stops: when it is full, the newest point takes the place of the
oldest sector's points, so the alert says the oldest track is next to go; marking stops at 500.

## 6. Limits

| Item | Limit |
|---|---|
| Waypoints | 500, numbers 1 to 999 |
| Courses | 40, numbers 1 to 99, 50 waypoints each |
| Name | 10 characters |
| Track | (track sectors - 1) x 255 points always held: a 1 MB area holds 55 080, about 275 km at 5 m apart, 825 km at 15 m and 2 750 km at 50 m |
| APRS log | (log sectors - 1) x 170 positions always held: 5 100 in a 1 MB area |
| RAM | the state with a course's request (about 350 bytes), the followed course's points (600 bytes), the waypoint list's 50 slots and distances (300 bytes), the course list (120 bytes) and the course open with its waypoints' slots (220 bytes); the APRS stations told apart while the map or the page is drawn (about 350 bytes) |
| Basemap | program flash: the blob (`nav_basemap_size`, 208 KB as built: 169 KB of lines, 79 KB of them streams, 46 KB tracks, 12 KB lakes and 10 KB the other water near the tracks, 26 KB of points, 13 KB of spot heights) and about 4 KB of code |

## 7. Basemap

`CONFIG_NAV_BASEMAP`, off by default; a board's `config.mk` turns it on with navigation. A blob in the program flash
(`nav_basemap`, `core/navigate/basemap_data.c`), read in place. The one built is the North Island of New Zealand and
its islands: a box from 172.30° E to 178.95° E and 34.10° S to 41.95° S, less the top of the South Island. The sources
are fetched for a box from 172.55° E to 178.70° E and 34.35° S to 41.70° S; the region reaches 30 to 40 km past it
over the sea, so the map's water goes on past the capes.

### 7.1 Sources

| Layer | Source | License |
|---|---|---|
| Lakes from 5 ha (cut to the coast's land) | NZ Lake Polygons (Topo, 1:50k), LDS layer 50293 (Toitū Te Whenua LINZ), through LINZ's ArcGIS feature service at 0.0001° (about 10 m) | CC BY 4.0 |
| Rivers, roads (highways and others), the larger towns | Natural Earth 10 m; a river near a track goes through LINZ's line or area of it (below) | public domain |
| The coast | the land of the New Zealand Contour-Interpolated 8m DEM (Toitū Te Whenua LINZ), at about 80 m | CC BY 4.0 |
| Peak heights, spot heights | the same DEM: a named peak's height at 8 m (the highest within 150 m of the named point); the spot heights from its summits that stand 30 m or more above their cols at 0.0025°, each placed and measured again at 8 m | CC BY 4.0 |
| Peaks, hills, mountains and volcanoes from 200 m; towns, cities and villages | the New Zealand Gazetteer (Toitū Te Whenua LINZ) | CC BY 4.0 |
| Huts and bivvies (the list has no open or closed: all of them, each name once) | DOC Huts (Crown Copyright: Department of Conservation Te Papa Atawhai 2026) | CC BY 4.0 |
| Tracks: walks (DOC's grades Easiest and Easy), tramping tracks and routes (Intermediate, Advanced, Expert), 5,100 km in the region | DOC Walking Experiences, its routes layer (Crown Copyright: Department of Conservation Te Papa Atawhai 2026) | CC BY 4.0 |
| Streams near the tracks: every river, stream, canal and drain within 250 m of a track, a named one within 1 km | NZ River Name Lines (Pilot), LDS layer 103632 (Toitū Te Whenua LINZ): Topo50's river, canal and drain centerlines with the map's names, through LINZ's ArcGIS feature service at 0.0001° | CC BY 4.0 |
| Lakes and ponds under 5 ha within 250 m of a track | NZ Lake Polygons (Topo, 1:50k), as the lakes | CC BY 4.0 |
| Wide rivers within 1 km of a track, as water | NZ River Name Polygons (Pilot), LDS layer 103631 (Toitū Te Whenua LINZ): Topo50's rivers and canals wide enough to draw as areas, through LINZ's ArcGIS feature service at 0.0001° | CC BY 4.0 |

`tools/fetch_basemap_data.py` fetches them (`tools/fetch_lakes.py` the lakes and the other water, `tools/fetch_streams.py`
the streams) and `tools/gen_basemap.py` builds the blob; the Map data workflow (`.github/workflows/map-data.yml`) runs both and leaves the blob in its log, which
`gen_basemap.py --c-from` turns into `basemap_data.c`. Names lose their macrons (the fonts are Latin-1) and run to 24
characters; "Mount", "Mt" and "Maunga" before a peak's name and a hut's "Hut" go. Peak and spot heights are the DEM's:
interpolated from 20 m contours, they can be up to about 20 m under the summit. The About page credits the sources.

### 7.2 Format

Little-endian, fields at any alignment. Positions are steps from the origin (the region's south-west corner).

| Offset | Size | Header field |
|---|---|---|
| 0 | 4 | Magic `0x4D424E54` ("TNBM") |
| 4 | 1 | Version, 3 |
| 5 | 1 | Flags: bit 1 the spot heights (bit 0, version 2's height grid, is never set) |
| 6 | 2 | Header size, 64 |
| 8 | 4 | Origin latitude, 1e-7 degree |
| 12 | 4 | Origin longitude, 1e-7 degree |
| 16 | 2 | Step, 1e-7 degree (2000: 22 m north to south) |
| 18 | 10 | Reserved, 0 |
| 28 | 8 | Lines: offset, length |
| 36 | 8 | Points: offset, length |
| 44 | 4 | Where the spot heights end |
| 48 | 12 | Reserved, 0 |
| 60 | 4 | Spot heights offset |

Lines are chunks of up to 255 vertices; a longer line goes on in the next chunk from the last vertex. A chunk: kind
(low 4 bits: coast, lake, river, highway, road, track, edge) and class (high 4 bits), the deltas' code order k (0 to 7), the
deltas' length in bytes (u16), the box (south, west, north, east, u16 steps each), the first vertex (latitude,
longitude), then the other vertices as latitude and longitude deltas. Each delta is zig-zag (0, -1, 1, -2 as 0, 1, 2,
3) and an Exp-Golomb code of order k: v + 2^k in binary, high bit first, after as many 0 bits as it has bits past
k + 1. The codes run on across bytes, high bit first; the last byte is padded with 0 bits, where the reader stops (no
code is all 0 bits). The generator gives each chunk the order that codes it shortest: about a fifth smaller than
varints. A pair of 0 and 0 lifts the pen: the pair after it moves to the start of another line, drawn from there.
Lakes, rivers, roads, tracks and edges are packed several lines to a chunk this way, a 0.25° tile at a time, each line's
next the nearest start to where it ended (a line going on from that point needs no pen up): a chunk's 16-byte header would cost
more than a short line's vertices. Chunks are sorted by class, then kind.

A point: kind (low 4 bits: town, peak, hut) and class, latitude and longitude (u16 steps), a peak's height (u16,
meters), the name (ASCII, NUL-terminated). Points are sorted by class, then kind, a peak by height.

Spot heights, heights with no name: the class 2 count and the class 3 count (u16 each), then each class's spots by
latitude, each a varint (7 bits a byte, the top bit set when more follow) of the steps north of the one before (the
first from the origin), then 3 bytes: the steps east in the low 15 bits, the height in tens of meters in the top 9.
`basemap_points` gives them after the named points, kind `BM_SPOT`, an empty name.

The coast's islands, the lakes' shores and the edge are closed rings: a ring's chunks go on one from the last's last
vertex, and its last vertex is its first. The edge is the region's outline (class 0): the water fill's outer ring
(7.4). A wide river's area near the tracks (7.3) is a ring too, its shore of the lake kind and, where the tracks' reach
cuts it, the rest of the edge kind, all of one class. No edge is drawn. A lake or river area is cut to the coast's
land, so the water is the region less the land plus the lakes and rivers: inside an odd number of the rings.

### 7.3 Classes

A class says from which scale a feature is drawn: lines and towns reach classes 1 and 2 a scale further out than the
marks (peaks, spot heights and huts), which crowd sooner; class 3 of both from 2 km in. The reader stops at the first
chunk or point of a finer class than asked for, and a class's spot heights at the first north of the box.

| Class | Lines and towns | Marks | Lines | Points |
|---|---|---|---|---|
| 0 | all scales | all scales | coast of islands from 50 km²; lakes from 300 km² | the larger towns |
| 1 | 50 km and in | 20 km and in | the other islands from 1 km²; lakes from 5 km²; the main rivers and the highways | towns; peaks from 1500 m or 600 m of prominence |
| 2 | 10 km and in | 5 km and in | lakes from 0.3 km²; the other rivers and roads; tramping tracks and routes | smaller towns and cities; peaks from 900 m or 250 m of prominence; huts; spot heights from 200 m of prominence |
| 3 | 2 km and in | 2 km and in | the other lakes, from 5 ha; walks (Easiest, Easy); the streams, smaller lakes, ponds and wide rivers near the tracks | villages; the other peaks, from 200 m; bivvies; the other spot heights |

A lake's shore may move a sixth of the lake's size (the side of a square of its area), from 30 m to 180 m; its islands
from 5 ha stay. That is 438 lakes in 12 KB (the fetch has about 1 000, from 2 ha: twice the bytes).

A track may move 0.0001° (about 10 m) from DOC's line, and its vertices then fall on the blob's coordinate step
(0.0002°: 17 m east to west, 22 m north to south): 1 542 lines with 37 000 vertices in 46 KB. Close in, their bends and
zigzags show as far as that step lets them.

A stream is kept where it is within 250 m of a track's line as DOC draws it, and a named river or stream within 1 km:
from the vertex before the first near one to the one after the last. It may move 0.0002° (the blob's step). That is
5 800 km of the region's 252 000 km, 12 000 stretches with 48 000 vertices, in 79 KB. A stream ends where it leaves the
tracks' reach. Topo50 draws the wider rivers as areas, which the layer leaves out.

A Natural Earth river is drawn through LINZ's line of it by a track, at its own class, so the river is drawn once, where
the Topo50 map has it. LINZ splits a river where another joins it, so its stretches named for the river ("Patea River"
for "Patea") are joined end to end first. A run of them that goes along the river's line (within 1.5 km of it on
average, its ends at least half its length apart on it) takes the place of that part of the line. The cut reaches as
far again past each end as the end is from the line, so the line slants into the run. 54 stretches, 24 km, are drawn
so.

A lake or pond under 5 ha is kept whole when it is within 250 m of a track: 147 of them, 85 ha. Its shore may move a
sixth of its size, at most 0.0002°; one that comes out under three vertices on the blob's step goes. The rivers
Topo50 draws as areas (the wider ones, which the streams leave out) are kept within 1 km of a track: their sections
joined, cut to that reach, their shores within 0.0002°. That is 181 parts, 11 km², 700 km of shore, in 10 KB with the
small lakes. Where the reach cuts an area, its ring goes on in the edge kind (7.2). A part of a river's area along its
Natural Earth line takes the place of that stretch of the line, as the streams' runs do: its first and last shore points
on the line (its shore within 1.5 km of it, over 100 m of it) stand for the run's ends. The part is then drawn at the
river's class, so the river has no gap at the coarser scales: 37 parts. Natural Earth's rivers are cut by the areas
first, then by the streams.

A peak's prominence is that of the DEM's summit within 400 m of it, how far it stands above its col. Within a kind,
the more important point first (a town by its size, a peak by its height and twice its prominence), a point nearer
than the class allows to one already placed moves to the next class, or out: towns 30, 12, 3 and 0.8 km apart for
classes 0 to 3, peaks 8, 2 and 0.4 km for 1 to 3, huts 0.8 and 0.15 km for 2 and 3. Then the 1200 peaks ranked
highest stay. Natural Earth's two peaks stand for the Gazetteer's summits within 1.5 km of them.

The spot heights are the DEM's other summits, 3200 of them: first those within 4 km of a track or a hut, then the
most prominent. One is left out within 0.5 km of a named peak, or within 3 km (class 2) or 0.9 km (class 3) of a named
peak or spot height of its class or coarser.

### 7.4 Drawing

Under the track, in this order: the water, then the lines, then the points' symbols (a town a ring, a peak a triangle, a
hut a house), then the waypoints, then the points' names where they fit (the waypoints' names and the APRS callsigns
first) and the spot heights, each a dot and its height in meters, dim, where the height fits beside the dot. With the
settings' Map names off (2.4 byte 102) the towns', peaks' and huts' names are left out and a peak shows its height
alone, as a spot height does; the symbols, the spot heights, the waypoints' names and the APRS callsigns stay.

The water is the sea, the lakes and the wide rivers near the tracks: a dark blue on the dark themes (Dark, High contrast, Night2), under the names and
the track, which stay brighter; a pale blue on Light; on a plain display (monochrome, Night) the dim color in a sparse
grid of dots, every 4 pixels on every 3rd row. A pixel is water when its center is inside an odd number of the rings of
the classes the scale draws (the edge, the coast, the lakes), as a ray from it to the left crosses them. The coast, lake
and edge chunks are read in a box round the plot and its rows run 2500 km to the left (north up: the plot's latitudes
west of its east edge); each edge's crossings with the rows' centers mark the first pixel right of each in the frame
buffer (pixel 0 for one left of the plot), and a walk along each row fills from a mark to the next. Outside the region
(the top of the South Island, beyond the box) nothing is filled: the map has no data there.

Water's lines are blue over it (the foreground on plain displays), roads are dim, highways solid and other roads
dashed (4 pixels on, 4 off), tracks in the foreground in short dashes (2 and 2) two pixels wide, as a topographic map draws them. On
a plain display water and highways are dashed too, so the track log is the one solid line. A peak's name has its
height.

## 8. New Zealand's clock and grid

`CONFIG_NAV_NZ` (off unless a board's config.mk turns it on) adds two things for use in New Zealand, both in
`core/navigate/nav_nz.c` and in integers only.

### 8.1 The clock

With no time zone set (127 in byte 56 of the state record), the clock is New Zealand's. `nav_zone_q` gives the clock's
offset at a time: the zone set, else `nav_nz_utc_q`. A build without the switch has no clock until a zone is set.

| Period | Offset |
|---|---|
| From the last Sunday of September, 2:00 standard time, to the first Sunday of April, 3:00 daylight time | UTC+13:00 (NZDT) |
| The rest of the year | UTC+12:00 (NZST) |

Both changes fall at 14:00 UTC on the Saturday before. `nav_nz_utc_q` finds the year and its two Sundays from the day
count since 2000-01-01, a Saturday. The rule is the one in force since 2007, and the arithmetic holds for 2000 to 2099.
The Chatham Islands' clock, 45 minutes ahead, is a time zone to set.

What follows:

- The trip page's sunrise and sunset are on the clock from the first fix, and Home's rows ([ui.md](ui.md) 2.7) have
  the time.
- Settings > Time zone says `NZ time` where it said `Not set`. OK opens the change without moving it. Up and Down
  step round a ring in which New Zealand's own clock lies between UTC+14:00 and UTC-12:00: Down from it gives
  UTC+14:00, then UTC+13:45 and on; Up from UTC+14:00, or Down from UTC-12:00, comes back to it.

### 8.2 The grid

`nav_nztm` gives a position on the New Zealand Transverse Mercator 2000 grid (NZTM2000, LINZS25002), the grid of the
Topo50 and Topo250 maps, to the meter; `nav_nztm_mm` gives it in millimeters.

| Parameter | Value |
|---|---|
| Ellipsoid | GRS80: a = 6 378 137 m, 1/f = 298.257 222 101 |
| Origin | latitude 0, longitude 173 E |
| Scale on the central meridian | 0.9996 |
| False origin | 1 600 000 m east, 10 000 000 m north |

The projection is the series LINZ publishes for the grid (Redfearn's): the meridian's arc to the latitude, then
powers of the longitude's distance from the central meridian, to the fifth in the easting and the sixth in the
northing. Angles and the series' factors are fractions of 2^30 in 64 bits and lengths are millimeters. Sines and
cosines come from Taylor's series, the radius of curvature from `nav_isqrt64`. The GPS's WGS84 position is taken as
it is: WGS84 and NZGD2000 differ by under a meter.

The grid is given from 25 S to 55 S within 8 degrees of the meridian (165 E to 179 W), where the terms left out come
to under 5 cm. Elsewhere `nav_nztm` returns false, and a screen shows latitude and longitude instead. The host test
checks 1443 places against Krueger's series in double precision (within 4 cm; 6 mm in the North Island) and seven
places against PROJ's values.

A screen writes the position as `E1819337 N5657955`: the easting, then the northing, seven digits each. Home's rows
use it.

## 9. Contour lines

`CONFIG_NAV_TOPO` (off unless a board's config.mk turns it on; needs `CONFIG_NAV_NZ`). The map draws contour lines
from heights kept as a file in the data flash. The firmware image holds none of it: the file is made on a computer
(`tools/gen_topo.py`) and loaded over the codeplug protocol (`tools/topo_write.py`, or the loader page of
`tools/topo_loader` in a browser), and it stays through firmware updates. Without a file the map is as it was.

The file made here is the North Island of New Zealand, on the NZTM2000 grid (8.2):

| Grid | A height every | Where | Tiles | Bytes |
|---|---|---|---|---|
| Base | 160 m | everywhere: 117,654 km² with the sea inside its blocks | 20,426 | 2,240,637 |
| Fine | 32 m | within 2 km of the basemap's tracks and huts: 14,671 km² | 22,923 | 3,994,266 |

With its tables the file is 6,451,702 bytes of the 6,619,136 it has room for.

### 9.1 Source

| Data | Source | License |
|---|---|---|
| Heights | New Zealand Contour-Interpolated 8m DEM (Toitū Te Whenua LINZ), which LINZ interpolated from the Topo50 maps' 20 m contours; read at 32 m from the copies inside its files | CC BY 4.0 |
| Where the fine grid is kept | the basemap's tracks (a point every 100 m along them) and huts (7.1) | CC BY 4.0 |

LINZ publishes the DEM as one GeoTIFF a Topo50 sheet: 24 km by 36 km, 3000 by 4500 heights. A fine height is the mean
of 4 by 4 of them (the file's own reduced copy), a base height the mean of 5 by 5 fine ones, so a sheet is 10 by 15
blocks of 2.4 km and both grids' squares fall on the sheets' edges. Heights are whole meters, rounded down; sea, and
a sheet LINZ has none for, is 0. The lines can be no better than the DEM, and the DEM no better than the Topo50
maps' contours it was made from.

### 9.2 The file

The file is at `hal_flash_map_t.openfw_flash` + 0x90000 and may reach `openfw_end`. The open-firmware layout has its
voice prompts there (their header is in the sector before) and the second area of its DMR ID database from +0xB8000
([open-firmware-cps.md](open-firmware-cps.md) 7.5, 7.6). Both uses can't be had at once:

| The flash holds | The map | The DMR ID database |
|---|---|---|
| A height file | has contour lines | has its first area alone, 256 KB: a database whose header says more is none (`dmr_iddb.c` asks `topo_there`) |
| A database written over the file | has none: the file's mark is gone | is whole |

All numbers are little-endian. The header is 64 bytes:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `TNTP` |
| 4 | 1 | Version, 1 |
| 5 | 1 | A height step, meters (1) |
| 6 | 2 | A base square's side, meters (160); a fine square's is a fifth |
| 8 | 4 | The first base sample's easting, meters |
| 12 | 4 | Its northing |
| 16 | 2 | Blocks across a sheet, and down it (10, 15) |
| 18 | 2 | Base squares along a block (15), fine tiles along a block (3) |
| 20 | 2 | Sheets across, and down (18, 22) |
| 22 | 1 | Fine squares along a fine tile (25) |
| 23 | 1 | The grid: 1 NZTM2000 |
| 24 | 4 | The file's length |
| 28 | 4 | CRC-32 of the file with this field as 0 (for a loader) |
| 32 | 4 | Where the mark is (0: none) |
| 36 | 4 | Where the blocks start |
| 40 | 4 | CRC-32 of the header and the sheet table, with this field and the one at 28 as 0 |

After it:

| Part | Content |
|---|---|
| Sheet table | 4 bytes a sheet, rows from the north, each from the west: where the sheet's block table is, 0 for a sheet with no land |
| Block tables | For each sheet with land, 3 bytes a block (rows from the north) and 3 more: where each block starts, and where the last ends. Two blocks at one offset: the first is all sea |
| Blocks | See below |
| Mark | The 16 bytes `TNTP still here.` between two blocks, at file offset 0x28000 or the first block boundary after it: where a DMR ID database's second area starts |

A block is a square of 15 base squares a side (2.4 km). It holds one base tile and up to nine fine tiles of 25 fine
squares a side (800 m). A tile has one more sample a side than squares, so its last row and column are the next
tile's first, and a fine tile's corners are where base samples are.

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | Which fine tiles the block has: bit 3 r + c for row r from the north, column c from the west |
| 2 | 2 | The base tile's code length (0: none, the block's base squares are all sea) |
| 4 | 2 each | Each fine tile's code length, in the order of the bits |
| | | The base tile's code, then the fine tiles' |

The reader (`topo.c`) checks the header, its CRC and the mark once, and again after a host's write session
(`codeplug_serial()` moved). It keeps three rows of samples, a 64-byte read buffer and the last sheet's table offset:
about 0.5 KB of RAM whatever the file's size. No offset or length from the file is used before it is checked against
the file's length, so a damaged file gives wrong lines or none, never a read outside the file.

### 9.3 A tile's code

A tile's first sample is 12 bits as it is. The others follow row by row, each as the difference from a guess made
from the samples before it. `topo_code.h` holds what the decoder and the encoder must do alike.

| Sample | Guess | Roughness |
|---|---|---|
| Inside the tile | (14 W + 9 N − 4 NW + 4 NE − 3 WW − 4 NN + 8) / 16 from the six samples west, north, north-west, north-east, two west and two north (the nearest stands in for one the tile hasn't) | \|W − NW\| + \|N − NW\| + \|NE − N\| |
| On the tile's edge | P1 + 7 (P1 − P2) / 8 from the two before it along that edge | 3 \|P1 − P2\| |

The weights inside are a least-squares fit to North Island country: about a tenth fewer bits than the plane through
the nearest three.

The roughness gives the sample's class, and the class the unit its difference is coded in:

| Roughness | 0 | 1–2 | 3–5 | 6–10 | 11–21 | 22–33 | 34–44 | 45 and up |
|---|---|---|---|---|---|---|---|---|
| Class | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
| Unit, steps | 1 | 1 | 1 | 1 | 3 | 5 | 7 | 9 |

A difference is rounded to the nearest whole count of its unit, and the sample the decoder has is the guess plus
count × unit (held to 0..4095). So a sample on gentle ground is exact, and one on steep ground is within 1, 2, 3 or 4
steps. A contour line moves far for a meter of height on gentle ground and hardly at all on steep ground, where the
lines stand close anyway. The classes' ends are where a unit moves a line a fifth of a square at most. Measured over
six sheets, the lines drawn from the decoded samples are 0.065 of a square from the exact samples' on average, 95 in
100 within 0.17 and 99 in 100 within 0.27 (9 m on the fine grid). A fine tile's code is 30% shorter than with every
sample exact.

Both ends guess from the samples as decoded, so the errors don't add up.

Against the 8 m DEM itself, on the sheets of Ruapehu (BJ34) and the Tararua Range (BN34): where a line drawn from the
decoded fine samples crosses a side of a square, the DEM's own 20 m line is 2.3 m away at the middle crossing, within
8 m at 95 in 100 and within 14 m at 99 in 100. With exact samples those would be 1 m, 7 m and 12 m: most of what is
left is the 32 m grid's.

Edges. Two tiles side by side hold the same samples along the edge they share, and a line must cross from one to
the other without a step. A tile's four corners are therefore exact (unit 1), and a sample on an edge is guessed from
that edge alone: the north and south edges from the west, the west and east edges from the north. Both tiles then
decode the same samples there. A fine tile next to base squares has no such match: a line can step there by the
difference between the two grids.

Runs. Inside a tile, class 0 (the four neighbors alike) starts a run at W's height: a 1 bit says 2^r more samples
keep it, a 0 bit and r bits say how many do before one that doesn't. r follows `topo_run_bits` (the block MELCODE of
JPEG-LS), up after a 1 and down after a 0. A run ends at the last sample before the east edge. The sample that ends
a run is a bit for down or up and its distance less one.

Counts. A count c is the value 2c for c ≥ 0, else −2c − 1, as a Golomb-Rice code: the value's high part as that many
1 bits and a 0, then its k low bits. A high part of 20 or more is twenty 1 bits and the value in 13 bits. k is the
least with count << k ≥ sum for the sample's model. A model keeps the sum of the counts' sizes and how many there
were, both halved at 32. There are 16: seven classes inside the tile, eight on its edges (class 0 too: an edge has
no runs) and the run's end. Each starts a tile at a fixed sum, base and fine tiles with their own. Bits are taken
from each byte's high end.

Averages over the file: 110 bytes a base tile and 174 a fine tile (2.1 bits a sample).

### 9.4 Drawing

`draw_map` calls `topo_lines` after the basemap's water and before its lines, so rivers, roads, tracks, the track
log and every mark are over the contours, and the sea and lakes (height 0, or level) have none.

| Scale | A line every | Every fifth, brighter | Grid |
|---|---|---|---|
| 20 m to 500 m | 20 m | 100 m | fine where the block has the tile, else base |
| 1 km | 50 m | 250 m | the same |
| 2 km | 100 m | 500 m | base |
| 5 km | 200 m | 1000 m | base |
| 10 km and out | none | | |

A fine square is 4 pixels at the 500 m scale and 2 at 1 km; a base square is 5 pixels at 2 km and 2 at 5 km.

The grid's place on the plot comes from three positions through `nav_nztm_mm`: the plot's center and the points
1 km north and 1 km east of it. Between them they give what a step east and a step south on the grid are in pixels,
with the grid's turn against true north (up to 3.5° in the North Island), the plot's own turn (Track up) and the scale
in four numbers. The lines so lie on the basemap and the track at any place and heading. Blocks within half the
plot's diagonal of its center are looked at; a block or a fine tile is read only when its corners' box touches the
plot.

A tile's rows come from the decoder one at a time with the row before. For each square between them the lines whose
heights lie between its corners' are drawn by marching squares: a line's ends are where its height falls between two
corners along a side, and a saddle is told by the mean of its four corners. A sample of s steps stands for s + 1/2,
so no corner is ever on a line. The base tile leaves out the squares a drawn fine tile covers.

| Display | Lines | Every fifth |
|---|---|---|
| Dark themes | `#70481E` | `#B07634` |
| Light | `#D8B890` | `#A87030` |
| Night themes and monochrome displays | the dim color, every other pixel | the dim color, solid |

A 16-color panel has room for the lines' two colors only if the header's text leaves it: `nav_draw` gives the map's
own colors their palette entries before anything is drawn (`map_reserve`, `gfx_reserve`: the track's, the
waypoints', the water's two, the APRS stations' when they are on, the lines' two when a file is there). The text's anti-aliased edges take the entries left, or the nearest shade.

While lines are drawn (a block of the file is on the plot), every name on the map is on a plate of the background
a pixel wider each side, as the APRS callsigns always are: the waypoints' names, the basemap's names and spot
heights. Without the plate the lines run through the letters.

The settings' Contour lines (2.4 byte 101, section 5) turns them off.

While a key moves the map (2, 4, 6 or 8 panning it, Up or Down zooming it) it is drawn at once without the lines, and
they come back 300 ms (`TOPO_SETTLE_MS`) after the last such key: `ui_navigate_tick` draws the map again then. Reading
and decoding the file's tiles is most of a redraw's time (a 1 km view decodes about 18 000 samples), so a held key or
a run of presses moves the map at the basemap's speed, and the lines are decoded once where it stops. A map moved
for any other reason (the radio moving, Auto zoom) draws its lines with it.

### 9.5 Making and loading a file

```
make -C tests/host topoTool
python3 tools/gen_topo.py --out north-island.topo [--radius 2000] [--work DIR]
python3 tools/topo_write.py north-island.topo [--port PORT]
python3 tools/topo_loader/build.py --out topo-loader.html [--map north-island.topo --label "North Island"]
```

`gen_topo.py` fetches the sheets (192 for the North Island, about a second each; `--work` keeps them), makes each
sheet's two grids, keeps the fine tiles within `--radius` of the built-in basemap's tracks and huts (`topoTool near`
lists them from the basemap in the tree: a point every 100 m along each track, and each hut; `--near` takes another
list of "latitude,longitude" lines), and has `topoTool pack` write the file. `topoTool check` then reads every tile
back with the radio's own reader. `topoTool info` tells how a file's bytes are spent. The same sheets, basemap and
tools make the same file byte for byte.

`topo_write.py` writes the file's 4 KB blocks over the fast codeplug protocol ([cps-fast.md](cps-fast.md)) in one
direct session: the block with the header first with the header erased, then the others, the header's block last. A
session cut short so leaves no file, never part of one. It skips blocks the radio already holds, and reads the file's
blocks back by CRC-32 at the end. `--check` compares and writes nothing. `--erase` takes a file off the radio (the
header's block is erased), for a DMR ID database that needs the room.

`tools/topo_loader/build.py` makes the same loader as one HTML page for Chrome or Edge on a computer, which open it
from the disk: Web Serial works from a file there, where ES modules loaded by path don't. `page.html`, `page.js` and
`loader.js` go in with the site's modules they import (`codeplug/fastlink.js`, `flasher/link.js`, `codeplug/iddb.js`),
each a function of its own scope in one script, and with `--map` a height map too, so the page needs nothing beside
it. It writes as `topo_write.py` does and checks every block after. Before it writes it reads the DMR ID database's
header and says when the database needs the room the file takes. A write stopped or cut short goes on from the blocks
already there; a session a closed page left open is ended first. Its waits end when the radio's bytes come, not at a
timer's turn: a browser holds the timers of a tab out of sight to once a second or less, which would stretch the write
into hours.

Tests: `topoTest` (tiles of six kinds of ground through the code and back on both grids, edges shared, the file's
tables, the header's checks, damage, the DMR ID database's room), `topoWriteClientTest.py` (the loader against
`cpsSimTopo`, a simulated radio built with the switch), `topoLoaderTest.mjs` (the page's logic against the same,
with `node --test`), and the `Nav contour lines` flows of `uiFlowTest` with the
small file of `tests/data/topo`. Its `Nav APRS callsigns clear of the lines` flows draw the stations among the contour
lines and the basemap's lines at 1 km to 5 km and on the Light theme, and check each callsign's plate pixel for pixel
against the callsign drawn alone on the background (the flows' `clear=` check): a line through a name fails them.
