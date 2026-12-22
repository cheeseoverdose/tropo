// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The Weather screen (docs/spec/weather.md 3.2): the air where the radio is. The reading Home and the APRS beacons
// use (ui_svc_weather): the instrument's on the programming cable while it is taken and fresh, else the nearest APRS
// station's the settings take. A row for each value the reading has, where it comes from and how old it is (one dim
// row without a reading), then the two sources' settings, which OK changes: Cable weather and APRS weather
#include "config.h"
#if CONFIG_WEATHER
#include <string.h>
#include "ui_nav.h"
#include "ui_svc.h"
#include "ui_svc_aprs.h"
#include "weather/weather.h"
#include "fmt.h"

// WR_NONE: the one row of a screen without a reading. WR_SRC_HOST, WR_SRC_APRS: the settings, always there
enum { WR_TEMP, WR_RH, WR_DEW, WR_BARO, WR_PRESS, WR_WIND, WR_FROM, WR_AGE, WR_NONE, WR_SRC_HOST, WR_SRC_APRS, WR_COUNT };
#define WR_OLD_HOST_S	60u		// as Home: the instrument sends every few seconds, so its link has dropped
#define WR_OLD_APRS_S	(20u * 60u)	// a station reports every 5 to 15 minutes

static ui_weather_t wx;
static uint8_t rows[WR_COUNT], nrows;
static uint32_t seen_serial, seen_age;

// The rows the reading has: read once a pass, by the count before the rows
static uint16_t wx_count(void)
{
	// A source's row keeps the focus when the rows above it come and go (a reading arrived, a source was switched)
	ui_frame_t *fr = ui_frame();
	uint8_t held = fr->scr == SCR_WEATHER && fr->focus < nrows ? rows[fr->focus] : WR_COUNT;
	nrows = 0;
	bool have = ui_svc_weather(&wx);
	for (uint8_t r = 0; r < WR_COUNT; r++) {
		bool on = have;
		switch (r) {
		case WR_TEMP: on = have && wx.temp_c10 != INT16_MIN; break;
		case WR_RH: on = have && wx.rh10 != 0xFFFFu; break;
		case WR_DEW: on = have && wx.dew_c10 != INT16_MIN; break;
		case WR_BARO: on = have && wx.baro_hpa10 != 0; break;
		case WR_PRESS: on = have && wx.press_hpa10 != 0; break;
		case WR_WIND: on = have && wx.wind_dms != 0xFFFFu; break;
		case WR_NONE: on = !have; break;
		case WR_SRC_HOST:
		case WR_SRC_APRS: on = true; break;
		default: break;
		}
		if (on)
			rows[nrows++] = r;
	}
	if (held == WR_SRC_HOST || held == WR_SRC_APRS) {
		for (uint8_t k = 0; k < nrows; k++) {
			if (rows[k] == held)
				fr->focus = k;
		}
	}
	return nrows;
}

static void deg_c(sbuf_t *b, int16_t c10)
{
	sb_fixed(b, c10, 1);
	sb_str(b, "\xb0" "C");
}

static void wx_item(uint16_t i, ui_item_t *it)
{
	if (i >= nrows)
		return;
	sbuf_t b, vb;
	sb_init(&b, it->label, sizeof it->label);
	sb_init(&vb, it->value, sizeof it->value);
	switch (rows[i]) {
	case WR_TEMP:
		sb_str(&b, TR(WX_LABEL_TEMPERATURE, TEXT_ALT_OPEN "Temperature" TEXT_ALT_NEXT "Temp" TEXT_ALT_CLOSE));
		deg_c(&vb, wx.temp_c10);
		break;
	case WR_RH:
		sb_str(&b, TR(WX_LABEL_HUMIDITY, "Humidity"));
		sb_u32(&vb, (wx.rh10 + 5u) / 10u, 1);
		sb_chr(&vb, '%');
		break;
	case WR_DEW:
		sb_str(&b, TR(WX_LABEL_DEW_POINT, "Dew point"));
		deg_c(&vb, wx.dew_c10);
		break;
	case WR_BARO:
		// reduced to sea level, as weather maps give it
		sb_str(&b, TR(WX_LABEL_BARO, "Baro"));
		sb_fixed(&vb, wx.baro_hpa10, 1);
		sb_str(&vb, " hPa");
		break;
	case WR_PRESS:
		// where the radio is, not reduced to sea level
		sb_str(&b, TR(WX_LABEL_STATION, TEXT_ALT_OPEN "Station pressure" TEXT_ALT_NEXT "Pressure" TEXT_ALT_CLOSE));
		sb_fixed(&vb, wx.press_hpa10, 1);
		sb_str(&vb, " hPa");
		break;
	case WR_WIND:
		// "SW 1.8 m/s": where it comes from, when known
		sb_str(&b, TR(WX_LABEL_WIND, "Wind"));
		if (wx.wind_from != 0xFFFFu) {
			sb_compass(&vb, wx.wind_from);
			sb_chr(&vb, ' ');
		}
		sb_fixed(&vb, wx.wind_dms, 1);
		sb_str(&vb, " m/s");
		break;
	case WR_FROM:
		// "Cable", or the station: "ZL1ABC-13 4.2 km NE", its call alone where that doesn't fit
		sb_str(&b, TR(WX_LABEL_FROM, "From"));
		if (wx.from == UI_WX_APRS) {
			if (wx.dist_m != UINT32_MAX) {
				sb_str(&vb, TEXT_ALT_OPEN);
				sb_str(&vb, wx.call);
				sb_chr(&vb, ' ');
				sb_range(&vb, wx.dist_m, wx.bearing);
				sb_str(&vb, TEXT_ALT_NEXT);
			}
			sb_str(&vb, wx.call);
			if (wx.dist_m != UINT32_MAX)
				sb_str(&vb, TEXT_ALT_CLOSE);
		} else {
			sb_str(&vb, TR(WX_VALUE_CABLE, "Cable"));
		}
		break;
	case WR_AGE:
		sb_str(&b, TR(WX_LABEL_UPDATED, "Updated"));
		sb_age(&vb, wx.age_s * 1000u);
		if (wx.age_s >= (wx.from == UI_WX_APRS ? WR_OLD_APRS_S : WR_OLD_HOST_S))
			it->flags |= UI_ITEM_WARN;
		break;
	case WR_NONE:
		sb_str(&b, TR(WX_EMPTY, "No weather reading"));
		it->flags |= UI_ITEM_DIM;
		break;
	case WR_SRC_HOST: {
		// The instrument on the programming cable's readings (a bridge's): taken, and used first while fresh
		aprs_cfg_t c;
		ui_svc_aprs_cfg(&c);
		sb_str(&b, tr(TRX(WX_ROW_CABLE_WEATHER, "Cable weather")));
		sb_str(&vb, c.wx_host ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	}
	default: {
		// APRS stations' weather: any station's, our callsign's (any SSID), none
		aprs_cfg_t c;
		ui_svc_aprs_cfg(&c);
		sb_str(&b, tr(TRX(WX_ROW_APRS_WEATHER, "APRS weather")));
		if (c.wx_heard == WEATHER_APRS_OFF) {
			sb_str(&vb, TR(VALUE_OFF, "Off"));
		} else if (c.wx_heard == WEATHER_APRS_MINE) {
			aprs_view_t v;
			if (ui_svc_aprs_view(&v) && v.call[0] != '\0') {
				char *dash = strchr(v.call, '-');
				if (dash != NULL)
					*dash = '\0';	// the callsign without our SSID: any of ours counts
				sb_str(&vb, v.call);
			} else {
				sb_str(&vb, tr(TRX(WX_VALUE_MINE, "Mine")));
			}
		} else {
			sb_str(&vb, tr(TRX(WX_VALUE_ALL, "All")));
		}
		break;
	}
	}
}

// OK on a source's row changes it. Stored with APRS's settings: Home, this screen and the beacons go by them
static void wx_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i >= nrows || (rows[i] != WR_SRC_HOST && rows[i] != WR_SRC_APRS))
		return;
	aprs_cfg_t c;
	ui_svc_aprs_cfg(&c);
	if (rows[i] == WR_SRC_HOST) {
		c.wx_host = !c.wx_host;
	} else {
		c.wx_heard = (uint8_t)((c.wx_heard + 1u) % WEATHER_APRS_COUNT);	// all, ours, none
	}
	ui_svc_aprs_set_cfg(&c);
	ui_dirty();
}

// Once a pass: draw again for a new reading, the settings, or the age's next second
bool ui_weather_tick(void)
{
	if (ui_frame()->scr != SCR_WEATHER)
		return false;
	ui_weather_t w;
	bool have = ui_svc_weather(&w);
	uint32_t serial = have ? w.serial | 0x80000000u : 0, age = have ? w.age_s : 0;
	if (serial == seen_serial && age == seen_age)
		return false;
	seen_serial = serial;
	seen_age = age;
	return true;
}

const ui_scr_def_t ui_weather_screen = {
	.name = "weather", .flags = SF_LIST | SF_FIELD, .prefix = TRN(TOOLS_ROW_WEATHER, "Weather"),
	.hint = TRN(HINT_BACK, "Back"),
	.count = wx_count, .item = wx_item, .select = wx_select,
};
#endif
