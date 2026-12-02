#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise KDP1 import, GNSS-driven SGP4 tuning and panel restoration."""

import argparse
from pathlib import Path
import struct

from replay_resident_cw import Decoder
from replay_resident_rx import GPIOC, IDR

PROFILE = 0xbff00
LINE1 = "1 06251U 62025E   06176.82412014  .00008885  00000-0  12808-3 0  398"
LINE2 = "2 06251  58.0579  54.0425 0030035 139.1568 221.1854 15.56387291  677"
POSITION = "GNRMC,194644.00,A,0000.000,N,15000.000,W,0,0,250606,,,A"


def tle(prefix):
    assert len(prefix) == 68
    checksum = sum(int(c) if c.isdigit() else int(c == "-") for c in prefix) % 10
    return prefix.encode() + str(checksum).encode() + b"\0"


def status(app):
    pointer = app.call("K10_Sat_Status")
    return bytes(app.cpu.mem_read(pointer, 24)).split(b"\0", 1)[0]


def prepare(elf, *, bad_checksum=False, position=POSITION):
    app = Decoder(elf)
    app.nor.extend(b"\xff" * (0xc0000 - len(app.nor)))
    app.nor[PROFILE:PROFILE + 148] = b"KDP1" + struct.pack("<I", 43500000) + tle(LINE1) + tle(LINE2)
    if bad_checksum:
        app.nor[PROFILE + 8 + 68] = ord("X")
    app.menu(1, b"SatRx")
    if bad_checksum:
        return app
    assert app.call("K10_Sat_Active") and app.call("K10_GNSS_Enabled")
    assert app.frequency == 43500000 and status(app) == b"WAIT GPS"
    app.feed(position)
    app.call("APP_Update")
    return app


def advance(app, count):
    app.set_value("gGlobalSysTickCounter", app.value("gGlobalSysTickCounter") + count)
    app.call("APP_Update")
    app.call("APP_Update")


def verify(elf):
    app = prepare(elf)
    assert app.frequency == 43500436 and status(app) == b"TRACKING", (app.frequency, status(app))
    pointer = app.call("K10_Sat_Look")
    azimuth, elevation, distance, velocity, age, receive, offset = struct.unpack(
        "<5dIi", app.cpu.mem_read(pointer, 48))
    assert 0 <= azimuth < 360 and 0 < elevation <= 90 and distance > 0 and velocity < 0
    assert 0 <= age < 1 and receive == 435004356 and offset == 4356
    labels = app.visible_text()
    assert f"AZ {int(azimuth)} EL {int(elevation)}" in labels and "4356 Hz" in labels
    advance(app, 400)
    assert not app.call("K10_Sat_Look") and app.frequency == 43500000 and status(app) == b"WAIT GPS"
    app.write32(GPIOC + IDR, 0)
    app.call("APP_Update")
    assert not app.call("K10_Sat_Active") and not app.call("K10_GNSS_Enabled")
    app.restored()

    app = prepare(elf, position=POSITION.replace("15000.000,W", "03000.000,E"))
    assert app.frequency == 43500000 and status(app) == b"BELOW HORIZON"
    app.set_value("gScreenToDisplay", 0)
    app.call("APP_Update")
    app.restored()

    app = prepare(elf, position=POSITION.replace("250606", "150706"))
    assert app.frequency == 43500000 and status(app) == b"TLE OUT OF DATE"
    app.menu(0, b"SatRx")
    app.restored()

    app = prepare(elf, bad_checksum=True)
    assert status(app) == b"CHECK KDP1" and not app.call("K10_GNSS_Enabled")
    app.restored()
    print("Resident Doppler: checksum, 435.00000 to 435.00436 MHz, sky geometry, stale fixes and recovery passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
