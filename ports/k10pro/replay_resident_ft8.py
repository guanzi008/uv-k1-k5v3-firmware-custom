#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay a GNSS-aligned FT8 audio slot through the resident ADC/DMA path."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_CODE

from replay_resident_audio import DMA
from replay_resident_cw import Decoder
from replay_resident_rx import GPIOC, IDR


class Ft8(Decoder):
    def call(self, name, *args, limit=500000):
        if name == "APP_Update":
            limit = max(limit, 25000000)
        return super().call(name, *args, limit=limit)

    def status(self):
        pointer = self.call("K10_FT8_Status")
        return bytes(self.cpu.mem_read(pointer, 24)).split(b"\0", 1)[0]


def verify(elf, pcm):
    app = Ft8(elf)
    app.menu(196, b"FT8Win")  # Capture the full 1234 Hz signal in the 75 Hz window.
    assert app.call("K10_FT8_Bin") == 196
    app.menu(1, b"FT8Rx")
    assert app.call("K10_FT8_Active") and app.call("K10_GNSS_Enabled")
    assert app.frequency == 14552500 and app.registers[0x47] == 0x6542 and not app.gate
    app.call("APP_Update")
    assert not app.call("K10_Audio_Active") and app.status() == b"WAIT UTC"
    app.feed("GPRMC,123529.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert not app.call("K10_Audio_Active")
    app.feed("GPRMC,123530.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.call("K10_Audio_Active") and app.status() == b"CAPTURING"

    first, _ = app.symbols["__bss_end__"]
    end, _ = app.symbols["_estack"]
    app.cpu.mem_write(first, b"\xa5" * (end - first))
    instructions = 0

    def count(*_):
        nonlocal instructions
        instructions += 1

    for index, block in enumerate(struct.iter_unpack("<96h", pcm.read_bytes())):
        samples = [max(0, min(4095, 2048 + (sample >> 4))) for sample in block]
        if index == 100:
            hook = app.cpu.hook_add(UC_HOOK_CODE, count)
            app.audio(samples)
            app.cpu.hook_del(hook)
        else:
            app.audio(samples)

    assert not app.call("K10_Audio_Active") and app.status() == b"DECODED", app.status()
    pointer = app.call("K10_FT8_Message", 0)
    assert pointer and not app.call("K10_FT8_Message", 1)
    assert bytes(app.cpu.mem_read(pointer, 35)).split(b"\0", 1)[0] == b"GJ0KYZ RK9AX MO05"
    labels = app.visible_text()
    assert "GJ0KYZ RK9AX MO05" in "".join(labels), labels
    area = bytes(app.cpu.mem_read(first, end - first))
    margin = next(index for index, value in enumerate(area) if value != 0xa5)
    assert margin >= 512, (margin, first, end)
    print(f"Resident FT8: stack high-water {end - first - margin} B, {margin} B margin")
    print(f"Resident FT8: {instructions} Thumb instructions for a representative DMA block")

    app.feed("GPRMC,123530.30,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert not app.call("K10_Audio_Active")
    app.feed("GPRMC,123545.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.call("K10_Audio_Active")
    app.write32(DMA, 6)
    app.call("APP_Update")
    assert app.status() == b"DMA OVERRUN" and not app.call("K10_Audio_Active")

    app.feed("GPRMC,123600.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.call("K10_Audio_Active")
    app.write32(GPIOC + IDR, 0)
    app.call("APP_Update")
    assert not app.call("K10_FT8_Active") and not app.call("K10_GNSS_Enabled")
    app.restored()
    print("Resident FT8: GNSS UTC slot, GJ0KYZ RK9AX MO05, DMA overrun and PTT restoration passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("pcm", type=Path)
    args = parser.parse_args()
    verify(args.elf, args.pcm)
