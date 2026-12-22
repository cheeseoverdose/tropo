<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->

# Weather

The air where the radio is (temperature, station pressure, humidity, dew point, wind), for Home, the Weather screen
and APRS ([aprs.md](aprs.md)): the reading in our beacons' comment, or the radio as an APRS weather station. It comes
from a weather
instrument on the host port, or from the weather reports of APRS stations the radio hears. Built with
`CONFIG_WEATHER`, which needs `CONFIG_APRS` and `CONFIG_HOSTLINK`: the instrument's lines come in through the APRS host
protocol (`core/aprs/aprs_host.c`), the stations' reports through APRS receive. Code: `core/weather/` (the readings and
the choice between them), `core/ui/ui_svc_weather.c` (the UI's view), `core/ui/ui_weather.c` (Tools > Weather),
`core/aprs/aprs_fmt.c` (`aprs_parse_weather`), `core/aprs/aprs_ax25.c` (heard reports, the beacons). Which radios build
it: [feature-matrix.md](../feature-matrix.md).

## 1. Model

A reading (`weather_t`): the air temperature and the dew point in 0.1 °C, the station pressure in 0.1 hPa, the relative
humidity in 0.1 %, the direction the wind comes from in degrees true and its speed in 0.1 m/s, each with its own
"unknown"; when it came; where it came from (`WEATHER_FROM_HOST`, `WEATHER_FROM_APRS`); and for an APRS station its
call, how far it is and which way, and the sea level pressure it sent. A serial moves with every reading taken and with
a change of the settings (`weather_serial`), so a reader that works something out from it does it again. Nothing is
stored: after a restart there is no reading until a source sends again.

Two sources, each with its own readings:

- **The instrument** on the host port (2): its latest reading, fresh for 10 minutes (`WEATHER_STALE_MS`).
- **APRS stations** (2.1): the weather reports of up to 4 stations (`WEATHER_APRS_MAX`), each fresh for 30 minutes
  (`WEATHER_APRS_STALE_MS`: a station reports every 5 to 15 minutes).

`weather_get` gives the reading to use, from the source closest to the radio: the instrument's while the settings
take it (5) and it is fresh, since it is where the radio is; else the nearest fresh APRS station's that the settings
take, near the radio: within `WEATHER_APRS_RANGE_M` (30 km), which needs both places known, or one of our own
callsign's stations at any distance (a home station of ours). Nearest by the distance from the radio's position
(`position_fix`: GPS, host or fixed) to the station's; one of ours whose place isn't known comes after every one whose
place is, and among those the newest report first; without a position of the radio, ours alone, the newest. `weather_local` gives the instrument's alone: what our beacons send (4).

The pressure is the station pressure: the air's pressure where the radio is. The instrument's barometer reads it. An
APRS station sends the sea level pressure: brought to
the radio's height through the standard atmosphere (`weather_station`, the inverse of 4.3), or to the station's own
height when the radio's isn't known; with neither there is no station pressure, only the sea level one. APRS reduces
the instrument's to sea level (4.3).

The host link and radio tasks write, the radio and UI tasks read: every call takes the radio core's copy lock
(`weather_set_lock`, short copies only).

## 2. Input: the host port

An NMEA 0183 MDA sentence (meteorological composite) as a `$` line on the host port, at the port's 115200 baud 8N1,
any talker, with its checksum (a line without one or with a wrong one is not taken):

    $WIMDA,29.887,I,1.0121,B,22.57,C,,C,59.39,,14.26,C,,T,,M,,N,,M*hh

| Field | Holds | Taken |
|---|---|---|
| 1, 2 | pressure, inches of mercury, `I` | when there is no pressure in bars |
| 3, 4 | pressure, bars, `B` | the station pressure |
| 5, 6 | air temperature, °C, `C` | yes |
| 7, 8 | water temperature, °C | no |
| 9 | relative humidity, % | yes |
| 10 | absolute humidity | no |
| 11, 12 | dew point, °C, `C` | yes |
| 13, 14 | wind direction, degrees true, `T` | yes (360 is 0) |
| 15, 16 | wind direction, degrees magnetic, `M` | no |
| 17, 18 | wind speed, knots, `N` | when there is none in m/s |
| 19, 20 | wind speed, m/s, `M` | yes |

Numbers are rounded half away from zero to the model's tenths. A field whose unit letter is another one, whose number is
malformed, or whose value is out of range is unknown: pressure 300.0 to 1100.0 hPa, temperatures -60.0 to 70.0 °C,
humidity 0 to 100 %, direction 0 to 360, speed under 100 m/s (200 knots). A sentence with neither a temperature nor a
pressure in it changes nothing. Any other `$` line is the position's, as before (it is taken only with KISS on).

**The port with KISS off.** The instrument needs no setting: with `CONFIG_WEATHER` the TNC protocol claims a `$` line
with Tools > APRS > KISS on USB off too ([aprs.md](aprs.md) 9). With KISS off the port takes weather sentences only:
a position sentence is dropped, and bytes outside `$` lines (a KISS frame) are dropped without
being decoded or tracked, so a stray 0xC0 on the line can't hold the port in a frame the instrument never closes. With
KISS off the radio also sends nothing on the port: nothing goes to the host from APRS (`host_emit`), and the host link's
TNC mode answers nothing. That matters on a radio whose PTT shares the host's line into the radio: a radio that starts
to send while the host is sending can latch the line low until it is powered off ([gotchas.md](gotchas.md) 16.5). So an
instrument on such a radio is used with KISS off.

The host link's TNC mode holds while lines come and ends after 30 s without any, like the hotspot and CPS modes
([cps-protocol.md](cps-protocol.md)). An instrument sending every few seconds keeps it, so the CPS can't take the port
until the instrument is unplugged or stops for 30 s.

An instrument that has no serial output (one that talks Bluetooth Low Energy to a phone) needs a bridge: a small
computer that reads it and writes the sentences. The tools for one, and its wiring to a radio's port, are the
radio's own business: the shared line is driven by an open collector, so a bridge that is off, starting or between
lines leaves it high ([hardware pages](radios.md)).

### 2.1 Input: APRS stations

A packet heard on the APRS frequency ([aprs.md](aprs.md) 5) is read for weather (`aprs_parse_weather`) after it has
updated the station list:

| Packet | Weather in it |
|---|---|
| Positionless weather report, `_MMDDHHMM` then the fields (APRS101 chapter 12) | `c` wind direction, `s` wind speed (right after `c`) |
| Position with the weather symbol `_` (any of `!`, `=`, `/`, `@`, uncompressed or compressed) | uncompressed: `DDD/SSS` wind direction / speed in mph; compressed: the course and speed bytes, the speed in knots; then the fields |
| Position report whose comment starts with the weather as our beacons write it (4.1), after any `/A=` height and a space | `22.6C`, `59%`, `1017hPa`, in that order, each when there; the temperature or the pressure must be there (a lone "59%" is too common in comments) |

The fields: a letter and a value of fixed width, `g` gust (3), `t` temperature °F (3, `-` first below zero), `r`,
`p`, `P` rain (3), `h` humidity % (2, `00` is 100 %), `b` sea level pressure in 0.1 hPa (5), `L`, `l` light (3), `#`
the rain counter (3); after `DDD/SSS` an `s` is the snow (3). A value of dots or spaces is unknown. The fields end at
the first letter that isn't one (the software and unit type, a comment) or a malformed value; what came before it
stays. Out of range, a value is unknown: temperature -99 to 199 °F, pressure 800.0 to 1100.0 hPa (the comment's whole
hPa the same). Temperatures convert to 0.1 °C rounded half away from zero, mph to 0.1 m/s.

A report with a temperature, humidity or pressure is kept (`weather_aprs`), with the station's call and SSID and where
it is: the packet's position and its `/A=` height, else the station list's last position for that call (no height).
A station heard again replaces its own report; a new one takes a free or stale slot, else the oldest. Reports are
kept whatever the settings say (`weather_get` applies them), so a change of the settings needs no new report. Not
kept: our own report from SSID 13 coming back through a digipeater while we send them (4.2); a station of ours with
SSID 13 while we don't is another radio's, and counts.

## 3. On screen

### 3.1 Home

With `CONFIG_HOME_INFO`, Home shows the reading as rows above the GPS's ([ui.md](ui.md) 2.7): Temperature, Humidity
and Baro, each when the reading has it, while there is a fresh reading, GPS on or off. Baro is the pressure at sea
level, as weather maps and the instrument's own app give it: the instrument's reduced at the position's height (4.3),
or what the APRS station sent; without either the row is the station pressure ("Station pressure", or "Pressure"
where that doesn't fit). An APRS station's reading has the station's call in place of the first label. A reading a
minute old from the instrument (`HW_OLD_S`: the bridge sends every few seconds, so its link has dropped), or 20 minutes
old from a station (`HW_OLD_APRS_S`), turns the rows to the warning color with its age in place of the first label;
at 10 minutes (the station's at 30) they go, or the next source's take their place. `ui_weather_t.baro_hpa10` carries
the sea level pressure (`ui_svc_weather`, with `position_fix`).

### 3.2 The Weather screen

The reading and its sources (`core/ui/ui_weather.c`, `SCR_WEATHER`): in Tools with no digit; a build without the Zones
list (`CONFIG_ZONE_LIST`) has it on the main menu instead, as its 4, and not in Tools. A row for each value the
reading has, Temperature, Humidity, Dew point, Baro (sea level), Station pressure (where the radio is), Wind ("SW 1.8
m/s"), then **From** (Cable, or the station's call with how far and which way, "ZL1ABC-13 4.2 km NE", the call alone
where that doesn't fit) and **Updated** (its age, in the warning color at Home's ages, 3.1). Without a reading, one
dim row: "No weather reading". It draws again with each reading and as the age moves.

Under them, always, the two sources' rows, which OK steps on:

- **Cable weather**: On (the default) or Off, the instrument's readings taken (5).
- **APRS weather**: All (the default), our callsign (shown as it is set, without the SSID: any SSID of ours counts;
  "Mine" without a callsign), or Off (5).

They are the radio's settings: Home and the beacons go by them too. A source's row keeps the focus when the rows
above it come and go (a reading arrived, a source was switched off). Whether our beacons send the reading is the APRS
page's alone (4).

## 4. APRS

The APRS page's **Send weather** row (`aprs_cfg_t.wx`, settings `aprs_wx`): Off, In beacon (the comment, 4.1; the
default), WX station (4.2). OK steps to the next in that order and wraps. A computer on the cable sets it with the
debug link's APRS SET field 27 (before Send now, say: [debuglink.md](debuglink.md) 3.16), and reads it as `set.aprs_wx`
in the `aprs_set` view section. Dimmed when nothing can be sent over the air. Over DMR the radio sends its position alone
([aprs.md](aprs.md) 8): the weather goes over FM (AFSK) only. Our beacons send the instrument's reading alone
(`weather_local`): never an APRS station's, which is that station's to send, and nothing while Cable weather is Off.

### 4.1 Comment

Our position beacons put the reading first in their comment, then the codeplug's comment after a space:

    !4903.50N/07201.75W[/A=000121 22.6C 59% 1017hPa On the hill

The temperature in 0.1 °C, the humidity in whole percent, the pressure reduced to sea level (4.3) in whole hPa, each
only when known; the pressure needs the position's height, so without one there is none. After an altitude's
`/A=000121` comes a space, so its six digits don't run into the temperature. The comment is cut at its limit
(`APRS_COMMENT_MAX`), the codeplug's part first. Without a fresh reading, or with Off, the comment is the codeplug's
alone. A beacon sent to APRS-IS ([aprs.md](aprs.md) 9.1) carries the same comment.

### 4.2 Weather station

With WX station, a beacon also sends a weather report from our callsign with SSID 13 (`APRS_WX_SSID`), the SSID
APRS uses for weather stations, when:

- the reading is fresh and has a temperature,
- we have stood still for 3 minutes (`APRS_WX_STILL_S`): a fixed position always stands still; a GPS or host position
  does while it stays within 50 m (`APRS_WX_STILL_M`) of where it was when the 3 minutes began, and a fix farther out
  starts them again from there; without a position nothing does. The speed doesn't count: a GPS at rest can read a
  few km/h, indoors most of all, and a limit on it would keep starting the time again,
- the last report is 5 minutes old (`APRS_WX_MIN_S`),
- and the beacon goes on RF.

The report goes in the same transmission, after the beacon, with the beacon's path (the RF queue holds two frames,
[aprs.md](aprs.md) 6). It is a complete weather report with a position and no timestamp (APRS101 chapter 12):

    Q1TST-13>APRDF0,WIDE1-1,WIDE2-1:!4903.50N/07201.75W_.../...g...t073h59b10165

The position uncompressed, the symbol `/_`, the wind's direction / speed in mph (360 for north) and the gust (never
known here) as dots when unknown, the temperature in whole °F (`t-04` below zero, `t...` unknown), the humidity in
whole % (`h00` for 100 %) and the pressure reduced to sea level in 0.1 hPa (`b10165`), each of the last two only when
known. With our own SSID 13 the beacon itself is the report: one frame, the same format, and to APRS-IS too when the
beacon goes there. Otherwise the report goes on RF only. The APRS page's view counts the reports (`wx_sent`).

A weather station stays put: APRS maps take a station that moves for a moving one, and the reports are about the
air where it stands. Hence the 3 minutes still; a radio that moves again goes on with its beacons alone.

### 4.3 Sea level pressure

APRS's pressure is the sea level pressure, as weather maps give it, so stations at different heights can be compared.
`weather_sea_level` reduces the station pressure through the standard atmosphere at the position's height:

    p0 = p x 101325 / P(h),  P(h) = 101325 (1 - 2.25577e-5 h)^5.25588 Pa

`P(h)` comes from a table every 250 m from -500 m to 6000 m, between two entries the line from one to the next less
the curve's bow (from the second difference), within 1 Pa of the formula. A height outside the table takes its nearest
end. The height is the position's: the fixed position's height, or the GPS's; without one, no pressure is sent.

## 5. Settings

`settings_t.aprs_wx` (offset 407, [settings-store.md](settings-store.md)): 0 Comment, 1 Off, 2 WX station
(`SETTINGS_APRS_WX_*`). A record from before reads 0, Comment. Saved with the rest of APRS's settings
([aprs.md](aprs.md) 11).

`settings_t.wx_src` (offset 412): which readings the radio takes, `aprs_cfg_t.wx_host` and `wx_heard`. Bit 0
(`SETTINGS_WX_NO_HOST`) set: not the instrument's (Cable weather Off). Bits 1-2: APRS stations' weather, 0 any
station's (`WEATHER_APRS_ALL`), 1 our callsign's with any SSID (`WEATHER_APRS_MINE`), 2 none (`WEATHER_APRS_OFF`). A
record from before reads 0: the instrument's and any station's, so with an instrument connected its reading wins and
without one the nearest station's is used. Saved with APRS's settings; APRS gives them to the weather service with our
callsign (`weather_set_sources`, from `aprs_wx_sources`) whenever either changes. "Our callsign" is APRS's
(`aprs_s.me`, the radio's name or the codeplug's callsign), never a fixed one; with none, no station is ours.

## 6. Tests

| Test | Covers |
|---|---|
| `tests/host/weatherTest.c` | MDA sentences: bars and inches, signs, units, ranges, checksums, talkers; freshness across the clock's wrap; the serial; the sea level reduction against the formula from -500 to 6000 m, and back (`weather_station`); the sources: the instrument first while fresh and taken, then the nearest APRS station, Off, our callsign's with any SSID, the serial with the settings; the nearest, unknown places, the newest; the station pressure at our height, the station's, neither; the station table |
| `tests/host/aprsTest.c` `test_weather_build`, `test_weather_parse` | The report's format against APRS101's example, the unknowns, signs and limits; the comment text, cut. Heard reports: positionless, with a position and `DDD/SSS`, timestamped, compressed, our own read back, comments with and without a height, what isn't weather; the fuzz reads them too |
| `tests/host/aprsRadioTest.c` (`aprsRadioTestWx`, built with `CONFIG_WEATHER`) | The port with KISS off: a weather line taken, a position line not; the beacon's comment, with and without a height, Off, a stale reading; the setting stored; the setting over the debug link (APRS SET field 27: each value saved and in the `aprs_set` view, one out of range refused); the weather station's reports: not before 3 minutes still, every 5 minutes, after the beacon in the same transmission, none without a reading, the beacon as the report with SSID 13; heard reports: the nearest station's used, the instrument's first, Cable weather Off (and no weather in our beacons), our callsign's, a callsign change, Off, stored and reloaded, an older record's defaults, our own report coming back, a radio's comment |
| `tests/host/uiFlowTest.c` | The APRS page's Send weather row; the Weather screen with and without a reading, its two sources' rows, what OK does on each and what each setting gives; Home's weather rows over the GPS's, alone with the station pressure, an old reading's age, under the last call, none without a reading, an APRS station's with its call; Tools > Weather with the instrument's, a station's, both, none |
