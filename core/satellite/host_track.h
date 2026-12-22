// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tropo Authors
// Tracking asked for by a computer on the cable (docs/spec/satellite.md 6.1): the debug link's SATELLITE TRACK
// operation hands the request to the screens, which do what picking a pass on Tools > Satellite does, so the radio
// shows the satellite it follows and Back there ends tracking as always. The request waits for the UI's next tick; a
// newer one replaces one still waiting. Called from the debug link's task alone.
#ifndef SATELLITE_HOST_TRACK_H
#define SATELLITE_HOST_TRACK_H

#include <stdbool.h>
#include <stdint.h>

// enabled: follow the installed record record_index; not: stop whatever is followed (record_index is not read)
void satellite_host_track(bool enabled, uint8_t record_index);

#endif
