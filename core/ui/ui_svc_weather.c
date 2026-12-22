// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The weather over core/weather for Home and the Weather screen (ui_svc.h). Without CONFIG_WEATHER the
// weak stand-in answers "none" (ui_svc_stub.c)
#include "config.h"
#if CONFIG_WEATHER
#include <string.h>
#include "ui_svc.h"
#include "weather/weather.h"
#include "position/position.h"
#include "hal_time.h"

_Static_assert(sizeof(((ui_weather_t *)0)->call) == sizeof(((weather_t *)0)->call), "the station's call fits");

bool ui_svc_weather(ui_weather_t *out)
{
	uint32_t now = hal_millis();
	// Where the radio is: the nearest station, and its pressure at our height (GPS, host or fixed)
	position_fix_t f;
	weather_here_t here = { false, 0, 0, WEATHER_ALT_NONE };
	if (position_fix(&f, now) != POSITION_SRC_NONE) {
		here.pos = true;
		here.lat = f.lat;
		here.lon = f.lon;
		here.alt_m = f.alt_m != POSITION_ALT_NONE ? f.alt_m : WEATHER_ALT_NONE;
	}
	weather_t w;
	if (!weather_get(&w, now, &here)) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	out->temp_c10 = w.temp_c10;
	out->press_hpa10 = w.press_hpa10;
	// Sea level: the station's own figure, or the instrument's reduced at the position's height, as APRS sends it
	// (docs/spec/weather.md 4.3)
	if (w.from == WEATHER_FROM_APRS) {
		out->baro_hpa10 = w.baro_hpa10;
	} else if (w.press_hpa10 != 0 && here.alt_m != WEATHER_ALT_NONE) {
		out->baro_hpa10 = weather_sea_level(w.press_hpa10, here.alt_m);
	}
	out->rh10 = w.rh10;
	out->dew_c10 = w.dew_c10;
	out->wind_from = w.wind_from;
	out->wind_dms = w.wind_dms;
	out->age_s = (int32_t)(now - w.ms) > 0 ? (now - w.ms) / 1000u : 0;
	out->serial = weather_serial();
	out->from = w.from == WEATHER_FROM_APRS ? UI_WX_APRS : UI_WX_HOST;
	memcpy(out->call, w.call, sizeof(out->call));
	out->dist_m = w.dist_m;
	out->bearing = w.bearing;
	return true;
}
#endif
