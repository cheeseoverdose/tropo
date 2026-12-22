<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->
<!-- Copyright (c) 2026 The Tropo Authors -->

# Navigation

On a radio with a GPS receiver, the radio keeps a track log of where you have been (**Record tracks**), stores waypoints
and courses through them, points the way to a waypoint or back along your track, and shows your trip, the day's sunrise
and sunset and an elevation profile. The map page is a plot of your track and waypoints, over the North Island of New
Zealand when the firmware carries its basemap (see [Basemap](#basemap)).

## Open the navigation pages

| From | Do |
|---|---|
| Menu | **OK**, **9** (**Navigation** on the main menu); also **OK**, **6** (**Tools**), **9** |
| The GPS page | **Tools > Position**, then **OK** |
| A side key | Assign **Map** to a key in **Settings > Keys** |

The pages are **Map**, **Pointer**, **Trip** and **Elevation**. Turn them with **Left** / **Right** or the knob, and
with **Up** / **Down** on every page but the map. Press **#** on any page for the navigation menu.

## Mark a waypoint

| Do | Result |
|---|---|
| **OK** on any page | A waypoint at your position, numbered (`001`, `002`, ...) |
| Hold **OK** | Type a name first, then the waypoint is marked |
| A side key | Assign **Mark waypoint** to a key in **Settings > Keys** |
| Hold **OK** on the map's crosshair | A waypoint where the crosshair is (see [Map](#map)) |

The radio needs a GPS fix to mark where it is. It stores up to 500 waypoints.

## Map

The map opens centered on you: an arrow when you move, a dot in a ring when you stand still. Your track is a line, waypoints
are squares with their names, a course's waypoints are joined, and a dashed line leads to where you are going. The
needle at the top right points north. **Up** zooms in and **Down** zooms out, from 20 m to 100 km for the scale bar.

| Setting (**#**, **0 Settings**) | Does |
|---|---|
| **Map up** | **North up**, or **Track up**: the map turns so the way you walk is up |
| **Auto zoom** | The map picks the closest scale that shows where you are going. **Up** or **Down** switch it off |
| **Map names** | **On** (the default) or **Off**: the names of towns, peaks and huts on the map ([Basemap](#basemap)). Off, a peak shows its height alone; your waypoints' names and the heard map's APRS callsigns stay |
| **Contour lines** | **On** (the default) or **Off**: the ground's contour lines ([Contour lines](#contour-lines)). **Not loaded** while the radio has no height map |

Move the map with **2** (north), **4** (west), **6** (east) and **8** (south). **7** and **9** make each press move
less or more: ten panning speeds, from an eighth of the scale bar to four bars. It starts at 4, half the scale bar
(250 m at the 500 m scale). The speed and its step show at the bottom for a moment ("Pan speed 5/10, 375 m"), and the
radio keeps the speed you set. A crosshair marks the middle, and the top lines show how far and which way it is from
you, and its coordinates. **OK** goes to it, holding **OK** marks a waypoint there. Only **5** centers the map on you
again: it stays where you moved it when you turn the page, open the menu or leave it, and when you come back to it, "5
to recenter" shows for a moment. Switching the radio off and on centers it.

A station you've heard on APRS can be put in the middle of the map: in **Tools > APRS > Stations heard**, select the
station and choose **Show on map** (under **Message**; only for a station that has sent its position). The heard map
opens (its title says **Heard**) with the crosshair on where the station was last heard and its callsign beside it, and
the top line shows how far and which way it is from you. **OK** goes to it and holding **OK** marks a waypoint there,
both named after the station; **5** puts the heard map back on you, and **Back** returns to the station. The other
stations you've heard show on the heard map too ([APRS stations](#aprs-stations)). Your navigation map never shows
them, and it is just as you left it when you come back to it.


### Basemap

Firmware built with the basemap (`CONFIG_NAV_BASEMAP`) draws the North Island of New Zealand and its islands under your
track, with the sea and the lakes filled in blue. More appears as you zoom in: the coast, the largest lakes and the main
cities at every scale; lakes over 5 km², highways, rivers and towns from 50 km; peaks over 1500 m (and the most
prominent) from 20 km; lakes over 30 ha, roads, tramping tracks and routes, and smaller towns from 10 km; huts, peaks
over 900 m and the most prominent spot heights from 5 km; short walks, the streams near the tracks, tarns and lakes from
5 ha, villages, bivvies, the other named peaks (from 200 m) and spot heights at 2 km and in. Spot heights are summits
with no name, most of them near the tracks and huts.

Near the tracks there is more water, from the Topo50 maps. The streams within 250 m of a track are there, and the named
rivers and streams within 1 km of one. The smaller tarns and ponds within 250 m are there too. The rivers wide enough for
Topo50 to draw as water are within 1 km, filled in blue. Away from the tracks there are none, so a stream or a wide
river ends where it leaves them. Where a river from the overview runs by a track, it follows the Topo50 river there.

| On the map | Is |
|---|---|
| Blue | Sea, lake or wide river, its shore a line (a sparse dot pattern on the Night theme and monochrome displays) |
| Blue line | River or stream |
| Solid gray line | Highway |
| Dashed gray line | Other road |
| Short bold dashes, white (black on Light) | Track: a walk, tramping track or route |
| Ring | Town |
| Triangle | Peak, with its height in meters |
| Dot and a number | Spot height: a summit's height in meters, to 10 m |
| House | DOC hut or bivvy |

The basemap is an overview, not a topographic map: the coast and the larger rivers away from the tracks can be a few
hundred meters out, a track and the water near it up to about 40 m, a peak's or spot height up to about 20 m low. The tracks are DOC's; tracks that aren't DOC's (farm, forestry)
aren't on it. Huts and tracks are DOC's lists when the firmware was built, open or not: check with DOC before you
count on one. Carry a map and compass in the hills. Its sources are on the
About page: Natural Earth, Toitū Te Whenua LINZ (elevation, the New Zealand Gazetteer, the lakes, rivers and streams)
and the Department of Conservation (huts and tracks), under CC BY 4.0 except Natural Earth (public domain).

### Contour lines

Firmware built with contour lines (`CONFIG_NAV_TOPO`) draws the shape of the ground under the map, in brown, once a
height map is loaded into the radio. The height map is a file of its own, not part of the firmware: load it once
and it stays through firmware updates. The one made for this firmware covers the North Island of New Zealand.

| Scale | A line every | The brighter lines |
|---|---|---|
| 20 m to 500 m | 20 m | every 100 m |
| 1 km | 50 m | every 250 m |
| 2 km | 100 m | every 500 m |
| 5 km | 200 m | every 1000 m |

From 10 km out the map has no contour lines.

Within about 2 km of a DOC track or hut the lines come from a height every 32 m, as close as the 1:50,000 map's
contours let them be. Farther from the tracks they come from a height every 160 m: the shape of the hills and
valleys, with the small spurs and gullies smoothed away. At the 2 km and 5 km scales the whole map uses the coarser
heights.

**Contour lines** in the navigation settings turns them off and on. It reads **Not loaded** when the radio has no
height map.

While you pan or zoom, the contour lines leave the map and come back a moment after you stop. The map moves much
quicker without them.

To load the height map you need a computer with Chrome or Edge, and the radio's programming cable. Open the contour
map loader, `topo-loader.html`, in the browser (a build's artifact has it: it asks for the map file,
`north-island.topo`; a copy with the map built in needs nothing else). Turn the radio on, plug in the cable, press
**Connect to the radio** and choose the cable's port, then **Load the map**. The file is 6.5 MB: over a programming
cable that takes about 20 minutes, and the tab stays open until it finishes. The page checks every block it wrote. If
it stops part way, press the button again: it goes on from the blocks already there.

`python3 tools/topo_write.py north-island.topo` from the firmware's source folder does the same (Python 3 with
pyserial; `--port` names the serial port when it isn't found).

With the Tropo Pi kit on the programming cable, its panel does it from a phone: **More > Firmware > Contour map**,
**Load the map**. The Pi has the file. It takes as long, and a load stopped part way goes on from the blocks already
there.

The height map takes the room of the DMR ID database beyond its first 256 KB. A callsign database of about 17,000
entries still fits; load a larger one and the contour lines are gone until you load the height map again.
**Remove the map from the radio** on the page, or `tools/topo_write.py --erase`, removes the height map.

The heights are Toitū Te Whenua LINZ's (the New Zealand Contour-Interpolated 8m DEM, CC BY 4.0), made from the
Topo50 maps' 20 m contours. Near the tracks the lines are within about 10 m of that DEM's own nearly everywhere; they
are no more right than the map they come from, cliffs and gorges are smoothed, and a summit shows a little lower
than it is. Carry a map and compass in the hills.

## Go to a waypoint

1. Press **#** for the navigation menu, then **2 Waypoints**. The nearest are first.
2. Select one and press **OK**. The Pointer page opens.

The arrow points to the waypoint relative to the direction you are walking. The radio has no compass, so the arrow
needs you to move; standing still, the page shows the bearing in degrees. **Arrived** shows within 20 m.

**Back to start** in the menu goes straight to the first point of your track. **Stop navigation** ends it.

## Courses

A course is a list of waypoints to walk to in turn, like a route on a handheld GPS.

| Do | How |
|---|---|
| Make one | **#**, **3 Courses**, **New course**. On its page **Add waypoint** adds one at the end; add as many as you need (50 at most) |
| Change one | In the list press **#** on it. **OK** on one of its waypoints: **Move up**, **Move down**, **Take out of the course** |
| Follow one | **OK** on it in the list, or **Follow** on its page. **Follow in reverse** walks it from its end |

While you follow a course, the Pointer page leads to its next waypoint and shows which it is (`HUT 3/5`), the way to
the end of the course and the time to get there at your speed. When you reach a waypoint (within 40 m, or passing it
on your way to the next) the radio beeps and goes on to the next one, wherever it is: on the map, on Home or in a
menu. Deleting a waypoint takes it out of every course.

## TracBack

**#**, **5 TracBack** leads you back along your own track, point by point, to where it starts: the way you came,
rather than straight like **Back to start**. The Pointer page shows the way to the start along the track. The radio
needs a fix and a track.

## Change or delete a waypoint

In the waypoint list, press **#** on a waypoint for its page: **Go to**, **Rename**, **Delete**, and its distance,
latitude, longitude and elevation.

## Track log

While **Record tracks** is **Yes** (the first item in the navigation menu, **Yes** each time the radio switches on), the
radio adds a point each time you have moved the **Track spacing** from the last one (15 m unless you change it), and
keeps the newest points when its space is full (about 55 000 points: about 275 km of track at 5 m, 825 km at 15 m, 2 750
km at 50 m). A gap of a minute without a fix starts a new line.

It records only on a GPS lock it can trust, so the first, wandering fixes after switching on don't draw a spike: 10
seconds of a strong fix (3D, 5 or more satellites, HDOP 2.5 or better), or a minute of a steady 3D fix where the bush
keeps the numbers down. Until then the map's top line reads **Waiting for GPS lock**. When the fix is lost for 5
seconds, it waits for the lock again.

| Setting (**#**, **0 Settings**) | Does |
|---|---|
| **Track spacing** | How far apart the track's points are: 5 to 50 m in steps of 5. **OK**, then **Up** / **Down** change it and **OK** ends. Closer points draw a finer line; wider ones hold a longer trip. At 5 or 10 m the GPS's wander (a few meters) can add points while you stand still |

| Menu item | Does |
|---|---|
| **Record tracks** | **Yes** (each time the radio switches on): the radio records your track, once its GPS lock is reliable (above). **No**: it records nothing, and the track it has stays (the map, TracBack and **Back to start** still use it). **No** lasts until the radio switches off |
| **Clear track** | Deletes the track (asks first). Waypoints and courses stay |

## Memory

**Settings > My radio > Memory** shows what is free: waypoints and courses left, the track log's free share, and about
how far it can still record at your track spacing before it writes over its oldest points.

| Row | Does (each asks first) |
|---|---|
| **1 Delete waypoints** | Every waypoint, and the courses with them (a course is a list of waypoints). New waypoints are numbered from `001` again |
| **2 Delete courses** | Every course. The waypoints stay |
| **3 Delete track** | The whole track log. Waypoints and courses stay |
| **4 Delete APRS tracks** | Other stations' tracks ([APRS stations](#aprs-stations)). Your own track stays |

### Memory nearly full

When the track log or the APRS tracks are 99% full, or 495 of the 500 waypoints are used, an alert comes up with a
beep, once each time the radio is switched on:

| Choice | Does |
|---|---|
| **1 Do not delete** (first) | Nothing. The line under it says what happens: a full track log keeps recording and writes over its oldest points; at 500 waypoints, marking stops |
| **2 Delete old track** | The oldest quarter of the track log |
| **3 Delete old waypoints** | The 50 oldest waypoints (by when they were marked), out of their courses too |
| **4 Delete old APRS** | The oldest quarter of the APRS tracks |
| **5 Delete all** | Every waypoint and course, the whole track and the APRS tracks (asks first) |

**Back** is the same as **Do not delete**.

## Copy to a computer

With the programming cable in, a computer can copy your track, waypoints and courses. Copying only reads them:
nothing on the radio changes, and the radio carries on recording while it copies.

- `tools/rfoundry_debug.py nav gpx -o trip.gpx` writes everything into a GPX file that mapping apps open: the track (a
  new segment at each gap), the waypoints, and each course as a route. `tools/rfoundry_debug.py nav` shows what the
  radio holds and its fix now.
- A small computer kept beside the radio can copy on its own each time the cable goes in. It asks for the points after
  the last one it has, so only new points cross the cable; a first copy of a full track log takes a minute or two.

A computer can also have the radio delete a day of its track, where you deleted that day from the computer's copy:
`tools/rfoundry_debug.py nav forget --since 2026-12-20 --until 2026-12-21` deletes the track's points between two
times (UTC), and a small computer beside the radio does it by itself. The radio takes a few seconds over a full track
log; then that part of the track is off the map. The rest of the track, your waypoints and your courses stay. Its room
in the track log is free again once the days before it are deleted too, or when the log has come round to it.

Copy before you delete a track or waypoints you want to keep, and before the track log fills: once it is full, its
oldest points are written over.

## APRS stations

With **APRS stations** on (**#**, **0 Settings**, **7**), the radio keeps other APRS users' tracks and shows them on the
heard map (a station's **Show on map**, above), not on your navigation map: their tracks, and where they were last an
arrow the way they are heading, with their callsign, zoomed out too (from the 2 km scale out a
waypoint's name gives way to a callsign where the two would meet). The arrow follows the course their radio sends, else
the way they moved from their last position; a station heard only once, standing still, is a dot. Where stations are
close together, their callsigns keep their places when one of them is heard again. Stations heard straight from their
radio (**simplex**) and through a digipeater both count; one that came from the internet through an iGate, or over DMR,
is left out. The radio decodes APRS only while it sits on the APRS frequency in FM (144.575 MHz in New Zealand): keep a
channel there while you walk.

| Setting (**#**, **0 Settings**) | Does |
|---|---|
| **8 APRS heard** | **All** (the default): stations heard direct and through digipeaters. **Simplex**: only positions heard straight from the other radio |
| **9 APRS range** | How far from you a station can be and still be shown: 10 to 100 km in steps of 10, then 150, 200 and 250 km, 10 km at first. **OK**, then **Up** / **Down** change it and **OK** ends. A station counts by where it was heard last: one that has moved out of range goes off the heard map, its older positions with it |
| **0 Old APRS tracks** | **On**: the older tracks too, on the heard map and the page. **Off** (the default): the last 24 hours |

These three are dimmed while **APRS stations** is off.

| Where | What |
|---|---|
| Heard map | Each station's track and where it is now, up to 16 stations, the ones heard most recently |
| **APRS** page (after Elevation; **Left** from the map) | Each station with an arrow to it, its callsign and how far. The arrows turn with the way you walk while you move (the top line says **Track up**), else north is up (**North up**). A station heard more than 15 minutes ago is dim |

The radio keeps their tracks apart from yours: about 5 100 positions, then the oldest are written over (the memory
alert warns at 99%). Stations more than 250 km from you aren't kept: no range shows them. **Settings > My radio >
Memory > Delete APRS tracks** deletes them and leaves your own track. A change of **APRS heard** or **APRS range**
applies to what the radio has kept, not only to what it hears next.

## Trip computer

The Trip page shows speed, trip odometer, moving and stopped time, moving and overall average speed, maximum speed,
the daylight left, and the day's sunrise and sunset where you are. **Reset trip** in the menu sets the trip to zero
(asks first). The trip is saved every 10 minutes and when the radio switches off.

Sunrise and sunset show as clock times once you set **Time zone** in the navigation settings; until then they show
how long until or since (`in 2:15`, `1:54 ago`). The first **OK** on **Time zone** starts from the whole hours your
longitude gives; **Up** / **Down** change it by 15 minutes and **OK** keeps it.

Firmware built for New Zealand (`CONFIG_NAV_NZ`) needs no setting there. **Time zone** reads **NZ time**: New
Zealand's clock, which moves to summer time and back by itself, so sunrise and sunset are clock times from the first
fix. To use another zone, press **OK** on **Time zone**, then **Up** or **Down**: **Down** goes to `UTC+14:00` and on
through New Zealand's hours, **Up** to `UTC-12:00`. One step past either end is **NZ time** again.

## Elevation

The Elevation page draws your recent track's heights over the distance walked, the newest at the right. While you
follow a course whose waypoints have heights, it draws the course instead, with a dot where you have come to. Under
it: your elevation, the ascent and the descent of the trip, and the highest point. The heights come from the GPS, so
they are good to about 10 m; ascent and descent count in steps of 10 m so that GPS wander adds nothing.

## North

Bearings and headings are from true north. To read them from magnetic north (to use them with a magnetic compass),
set **North** to **Magnetic** in the navigation settings and enter the **Magnetic variation** for where you are, east
or west (about 20° to 25° east in New Zealand); they then show as `291°M`.
