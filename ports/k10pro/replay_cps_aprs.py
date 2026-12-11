#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay the wired K8 APRS request through the linked CPS parser and TX path."""

import argparse
from pathlib import Path
import struct

from replay_resident_aprs import Beacon, beacon_nor, frame as ax25
from replay_resident_cps import body, frame, hello


def verify(elf):
    app = Beacon(elf, beacon_nor())
    stream = 0x20003800

    def exchange(command):
        app.cpu.mem_write(stream + 154, b"\0\0")
        for octet in frame(command):
            app.call("K10_CPS_Receive", stream, octet)
        size, = struct.unpack("<H", app.cpu.mem_read(stream + 154, 2))
        return body(bytes(app.cpu.mem_read(stream, size)))

    app.set_value("cdc_acm_k10_open", 1)
    app.call("K10_CPS_Reset", stream, 0)
    assert exchange(hello())[4:14] == b"8.01.F4HWN"
    payload = ax25(b">APRS LOOPBACK")
    request = struct.pack("<HHI", 0x02dd, 132, len(payload)) + payload.ljust(128, b"\0")
    bad = bytearray(request)
    bad[8] ^= 1
    assert exchange(bad) == b"\xde\x02\x04\0\x01\0\0\0"
    app.no_pa()
    assert exchange(request) == b"\xde\x02\x04\0\0\0\0\0"
    assert app.pa_enabled
    app.tick(5)
    for _ in range(2500):
        app.interrupt()
    app.tick()
    assert not app.pa_enabled
    app.press()
    assert not app.pa_enabled  # The port remains in programming mode.
    app.ptt(False)
    app.set_value("cdc_acm_k10_open", 0)
    app.press()
    assert app.pa_enabled
    print("CPS APRS: damaged FCS rejected, valid frame ACKed and modulated, PTT restored when USB closed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
