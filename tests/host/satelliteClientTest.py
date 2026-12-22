#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Tropo Authors
"""tools/satellite_tle.py against cpsSimSat (cpsSim as a radio with satellite tracking: the real inventory store
behind the real SATELLITE command, on a simulated flash). The installer's own tests (satelliteTleTest.py) use a
stand-in for the radio, and the store's (satelliteStoreTest.c) a stand-in for the installer; here the two meet: an
empty radio read, an inventory with frequency profiles installed and read back, kept over a restart, replaced by a
smaller one, the full ten with the longest names, a profile outside the radio's bands refused before anything is
written, and a transfer cut before its commit leaving the inventory as it was. Run by `make -C tests/host`."""
import datetime as dt
import os
import select
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import rfoundry_debug  # noqa: E402
import satellite_tle as tle  # noqa: E402

failures = 0
checks = 0


def check(cond, what):
    global failures, checks
    checks += 1
    if not cond:
        print(f"FAIL {what}")
        failures += 1


class SimPort:
    """cpsSimSat's stdin and stdout as the port a DebugLink reads and writes"""

    def __init__(self, argv):
        self.p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)

    @property
    def in_waiting(self):
        return 1 if select.select([self.p.stdout], [], [], 0.02)[0] else 0

    def read(self, _n=1):
        if not select.select([self.p.stdout], [], [], 0.02)[0]:
            return b""
        return os.read(self.p.stdout.fileno(), 4096)

    def write(self, data):
        self.p.stdin.write(data)

    def close(self):
        """The cable out: the simulator writes its flash to its --dump file and ends"""
        try:
            self.p.stdin.close()
        except OSError:
            pass
        self.p.wait(timeout=10)

    def cut(self):
        """Power off with nothing saved"""
        self.p.kill()
        self.p.wait(timeout=10)


def checksum(line):
    return line + str((sum(int(c) for c in line if c.isdigit()) + line.count("-")) % 10)


def record(catalog_id, name, incl="51.6400", motion="15.50000000"):
    """A valid element set whose epoch is today, as a provider would send it"""
    now = dt.datetime.now(dt.timezone.utc)
    epoch = f"{now.year % 100:02d}{now.timetuple().tm_yday:03d}.25000000"
    line1 = f"1 {catalog_id:05d}U 98067A   {epoch}  .00001000  00000-0  10000-4 0  999"
    line2 = f"2 {catalog_id:05d} {incl:>8} 120.0000 0005000  10.0000  20.0000 {motion}12345"
    assert len(line1) == 68 and len(line2) == 68, (len(line1), len(line2))
    return {"catalog_id": catalog_id, "name": name, "line1": checksum(line1), "line2": checksum(line2)}


def profile(catalog_id, rx_hz, tx_hz, tone=0):
    return {"catalog_id": catalog_id, "rx_hz": rx_hz, "tx_hz": tx_hz, "tx_tone_tenths": tone}


def main():
    sim = os.path.join(HERE, "cpsSimSat")
    with tempfile.TemporaryDirectory(prefix="rfoundry sat ") as d:
        dump = os.path.join(d, "flash.bin")
        state = {"first": True}

        def radio():
            argv = [sim, "--dump", dump] + ([] if state["first"] else ["--image", dump])
            state["first"] = False
            port = SimPort(argv)
            return port, rfoundry_debug.DebugLink(port="sim", s=port, timeout=2.0)

        # A radio that never had an inventory: the capability, nothing installed
        port, link = radio()
        capacity, entries = tle.radio_inventory(link)
        check(capacity == tle.MAX_PROFILES and entries == [], f"an empty radio: capacity {capacity}, {entries}")

        # Four satellites with their frequencies: three the firmware's own table has, one it doesn't (a profile's
        # values are whatever the installer stages, inside the radio's bands)
        first = [record(25544, "ISS"), record(27607, "SO-50", "64.5500", "14.76000000"),
                 record(61781, "AO-123", "97.4000", "15.20000000"), record(99998, "A satellite of our own")]
        profiles = [profile(25544, 437800000, 145990000, 670), profile(27607, 436795000, 145850000, 670),
                    profile(61781, 435400000, 145850000, 670), profile(99998, 435123000, 145987500, 885)]
        result = tle.install_records(link, first, profiles=profiles)
        validated = {r["catalog_id"]: r for r in tle.validate_records(first)}
        want = {cid: int(r["epoch"].timestamp()) for cid, r in validated.items()}
        check(result["count"] == 4 and dict(result["inventory"]) == want, f"four installed: {result}")
        check(result.get("frequency_profiles") == profiles, "the four profiles read back as staged")
        link.close()

        # After a restart the inventory and the profiles are the flash's
        port, link = radio()
        capacity, entries = tle.radio_inventory(link)
        check(dict(entries) == want, f"kept over a restart: {entries}")
        check(tle.radio_frequency_profiles(link) == profiles, "the profiles kept over a restart")

        # A profile outside the radio's bands (a 10 m uplink) is refused before anything is written
        try:
            tle.install_records(link, [record(27607, "SO-50")], profiles=[profile(27607, 436665000, 29472000)])
            check(False, "a 10 m uplink was accepted")
        except tle.SatelliteTleError as e:
            check("bands" in str(e), f"a 10 m uplink refused: {e}")
        check(dict(tle.radio_inventory(link)[1]) == want, "and the inventory is as it was")

        # A transfer cut before its commit (the cable pulled, the power gone): the inventory is as it was
        cut = tle.validate_records([record(43017, "AO-91")])
        stream = tle._serialize_records(cut)
        crc = zlib.crc32(stream) & 0xFFFFFFFF
        begin = tle._request(link, tle.OP_REPLACE_BEGIN, struct.pack("<HHI", 1, len(stream), crc))
        transaction = struct.unpack("<H", begin)[0]
        tle._request(link, tle.OP_DATA, struct.pack("<HH", transaction, 0) + stream[:tle.DATA_CHUNK_MAX])
        port.cut()
        port, link = radio()
        check(dict(tle.radio_inventory(link)[1]) == want, "a transfer cut before its commit changes nothing")
        check(tle.radio_frequency_profiles(link) == profiles, "nor the profiles")

        # A replacement: what isn't in it is gone
        second = [record(27607, "SO-50", "64.5500", "14.76000000"), record(43017, "AO-91", "97.6000", "14.80000000")]
        profiles2 = [profile(27607, 436795000, 145850000, 670), profile(43017, 145960000, 435250000)]
        result = tle.install_records(link, second, profiles=profiles2)
        check(sorted(dict(result["inventory"])) == [27607, 43017], f"replaced by two: {result['inventory']}")
        check(tle.radio_frequency_profiles(link) == profiles2, "with their two profiles")

        # The most a radio takes: ten, with names of the longest length, their profiles in chunks; an eleventh refused
        ten = [record(40000 + i, ("Satellite %d " % i).ljust(tle.MAX_NAME_BYTES, "x")) for i in range(10)]
        profiles10 = [profile(40000 + i, 435000000 + 25000 * i, 145800000 + 12500 * i, 670 if i % 2 else 0)
                      for i in range(10)]
        result = tle.install_records(link, ten, profiles=profiles10)
        check(result["count"] == 10 and result.get("frequency_profiles") == profiles10, "ten, the most, with profiles")
        try:
            tle.install_records(link, ten + [record(40010, "One too many")],
                                profiles=profiles10 + [profile(40010, 435500000, 145900000)])
            check(False, "eleven accepted")
        except tle.SatelliteTleError:
            check(len(tle.radio_inventory(link)[1]) == 10, "eleven refused, the ten kept")
        link.close()

        # ... and it is all there after the next start
        port, link = radio()
        check(sorted(cid for cid, _ in tle.radio_inventory(link)[1]) == [40000 + i for i in range(10)],
              "the ten after a restart")
        check(tle.radio_frequency_profiles(link) == profiles10, "and their profiles")
        link.close()

    print(f"# satelliteClientTest {'FAILED' if failures else 'PASSED'} ({checks} checks, {failures} failures)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
