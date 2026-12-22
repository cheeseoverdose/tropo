#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Tramper Nav Basic Authors
# Copyright (c) 2026 The Tropo Authors
"""navCopyTest: a navigation copy end to end (docs/spec/debuglink.md 3.31) between tools/rfoundry_debug.py and a
simulated radio (tests/host/sim/navSim.c: the real navigation core and NAV command behind the real frame parser).

    python3 navCopyTest.py ./navSim

INFO, the whole track in pages, a copy that carries on from its last place after more walking (only the new points),
a weather sentence between requests (the radio takes it as a line, the link carries on), the waypoints and the course,
the GPX the tool writes from it all, a time span of the track deleted (FORGET: the copy's owner deleted that walk) and
the copy after it, and a clear (the old place answered as from the oldest, nothing left).
"""
import os
import select
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "tools"))
import rfoundry_debug as rd  # noqa: E402

checks = failures = 0


def check(cond, what):
    global checks, failures
    checks += 1
    if not cond:
        failures += 1
        print(f"FAIL {what}")


class Pipe:
    """The simulated radio's standard input and output as a port for rfoundry_debug.DebugLink"""

    def __init__(self, proc):
        self.p = proc
        os.set_blocking(proc.stdout.fileno(), False)

    @property
    def in_waiting(self):
        return 0

    def read(self, n=1):
        r, _, _ = select.select([self.p.stdout], [], [], 0.02)
        if not r:
            return b""
        return os.read(self.p.stdout.fileno(), 4096)

    def write(self, data):
        self.p.stdin.write(data)
        self.p.stdin.flush()

    def line(self, text):
        """A line for the radio's other protocols, with the gaps a host leaves around it"""
        time.sleep(0.06)
        self.write(text.encode() + b"\r\n")
        time.sleep(0.06)

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=5)


def place_of(link, k):
    """The place of the track's k-th point as it is now (0: the oldest), a page at a time"""
    at, n = None, 0
    while n <= k:
        got, at, _, _ = link.nav_track(at, min(60, k + 1 - n))
        if not got:
            return None
        n += len(got)
    return at


def main():
    sim = sys.argv[1] if len(sys.argv) > 1 else "./navSim"
    proc = subprocess.Popen([sim, "4000"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    port = Pipe(proc)
    link = rd.DebugLink(s=port, timeout=2.0)
    check(link.ping(b"nav") is not None, "ping")
    info = link.nav_info()
    check(info["version"] == 1 and "ready" in info["flags"] and "recording" in info["flags"], f"info flags {info}")
    check(info["waypoints"] == 4 and info["courses"] == 1, "info counts")
    check(info["oldest"] == (1, 0) and info["newest"] is not None, "info ends")
    fx = info["fix"]
    check(fx is not None and abs(fx["lat"] + 37.669) < 0.06 and abs(fx["lon"] - 175.144) < 0.06, f"fix {fx}")
    check(fx["time"] is not None and fx["time"] > 1764000000 and info["zone_min"] in (720, 780), "fix time and zone")
    check(info["trip"]["odo_m"] > 1000 and info["trip"]["ascent_m"] > 100, f"trip {info['trip']}")

    # The whole track: pages until no more, three segments, times rising
    pts, last = link.nav_track_all()
    check(len(pts) == info["points"] and len(pts) > 67 * 2, f"{len(pts)} points of {info['points']}")
    check(sum(p["seg"] for p in pts) == 3 and pts[0]["seg"], "three segments")
    check(all(b["time"] > a["time"] for a, b in zip(pts, pts[1:])), "oldest first")
    check(last == info["newest"], "the last place is the newest")

    # Nothing new: no points, the same place; then a weather sentence and a walk: only the new points
    got, last2, from_oldest, more = link.nav_track(last)
    check(got == [] and last2 == last and not from_oldest and not more, "nothing new")
    port.line("$WIMDA,29.887,I,1.0121,B,22.57,C,,C,59.39,,14.26,C,,T,,M,,N,,M*20")
    port.line("$SIM,walk,1500")
    new, last3 = link.nav_track_all(last)
    check(60 <= len(new) <= 200 and new[0]["seg"] and new[0]["time"] > pts[-1]["time"], f"{len(new)} new points")
    check(last3 > last, "the place moved on")
    whole, _ = link.nav_track_all()
    check(whole == pts + new, "the copy joins up")

    wpts = link.nav_waypoints()
    check([w["name"] for w in wpts] == ["CARPARK", "LOOKOUT", "TRIG", "SUMMIT & 1"], f"waypoints {wpts}")
    check([w["symbol"] for w in wpts] == [0, 0, 1, 0] and all(w["time"] for w in wpts), "symbols and times")
    courses = link.nav_courses()
    check(courses == [{"number": 1, "name": "RIDGE", "points": [1, 2, 4]}], f"courses {courses}")

    # The GPX the tool writes: parses, with the segments, waypoints and the route
    gpx = rd.nav_gpx(whole, wpts, courses)
    ns = {"g": "http://www.topografix.com/GPX/1/1"}
    root = ET.fromstring(gpx)
    segs = root.findall("g:trk/g:trkseg", ns)
    check(len(segs) == 4 and sum(len(s) for s in segs) == len(whole), "GPX segments and points")
    check([w.find("g:name", ns).text for w in root.findall("g:wpt", ns)][-1] == "SUMMIT & 1", "GPX waypoint names")
    rte = root.findall("g:rte/g:rtept", ns)
    check([r.find("g:name", ns).text for r in rte] == ["CARPARK", "LOOKOUT", "SUMMIT & 1"], "GPX route")
    check(root.find("g:trk/g:trkseg/g:trkpt/g:time", ns).text.endswith("Z"), "GPX times in UTC")

    # A time span deleted: the second walk (the second segment). How the deletes stand, the delete done by the radio's
    # housekeeping, the track without those points and the next walk a segment still; a copy that had it all gets
    # nothing new; one whose place was a deleted point goes on after them
    starts = [i for i, q in enumerate(whole) if q["seg"]]
    a, b, c = starts[1], starts[2], starts[3]
    before, inside, older = place_of(link, a - 1), place_of(link, a + 3), place_of(link, c - 1)
    check(None not in (before, inside, older) and before < inside < older < last3, "the places in order")
    check(link.nav_forget() == (0, 0), "no delete waiting")
    check(link.nav_forget_wait(whole[a]["time"], whole[b]["time"]), "the delete done")
    check(link.nav_forget() == (0, 1), "one done")
    left, last5 = link.nav_track_all()
    check(left == whole[:a] + whole[b:], f"the walk gone: {len(left)} of {len(whole)} points")
    check(last5 == last3 and link.nav_track(last3)[0] == [], "the place as it was")
    for at, what in ((before, "from before the gap"), (inside, "from a deleted point")):
        got, end = link.nav_track_all(at)
        check(got == whole[b:] and end == last3, what + ": on after it")
    try:
        link.nav_forget(whole[b]["time"], whole[b]["time"])
        refused = False
    except rd.DebugLinkError:
        refused = True
    check(refused, "a span of nothing refused")
    # The newest walk deleted too: a copy that hasn't it gets nothing, and its place moves to the newest slot's
    check(link.nav_forget_wait(whole[c]["time"], whole[-1]["time"] + 1), "the newest walk deleted")
    got, at, from_oldest, more = link.nav_track(older)
    check(got == [] and not more and not from_oldest and at == last3 == tuple(link.nav_info()["newest"]),
          "past the deleted points")
    check(link.nav_track_all()[0] == whole[:a] + whole[b:c], "what is left")

    # A clear: the old place is no longer held, and nothing comes; the next copy starts from nothing
    port.line("$SIM,clear")
    got, last4, from_oldest, more = link.nav_track(last3)
    check(got == [] and from_oldest and last4 is None and not more, "after a clear")
    check(link.nav_info()["oldest"] is None, "an empty track")

    link.close()
    err = proc.stderr.read().decode()
    check("line 1: $WIMDA" in err and "1 lines" in err, f"the radio took the weather line: {err!r}")
    print(f"navCopyTest: {checks} checks, {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
