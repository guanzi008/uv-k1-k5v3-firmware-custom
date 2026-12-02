#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Play generated 8 kHz CW through the linked firmware's ADC and DMA model."""

import argparse
import math
from pathlib import Path
import struct

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident_audio import ADC, CH, CONFIG, DMA, TIMER
from replay_resident_gnss import GPS

BLOCK = 96
MESSAGE = ("-.-.", "--.-", " ", "...", "---", "...", ".----", "..--..")


class Decoder(GPS):
    def __init__(self, elf):
        super().__init__(elf)
        self.ignore("SYSTICK_DelayUs")
        self.ignore("ST7565_FixInterfGlitch")
        self.set_value("gScreenToDisplay", 1)
        self.write32(0x40021040, 1 << 9)
        self.write32(0x40021038, 1)
        self.write32(ADC + 8, 1)
        self.write32(ADC + 0x38, 8)
        self.write32(CONFIG, 0x4b)
        self.write32(TIMER + 0x2c, 77)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.ack, begin=DMA + 4, end=DMA + 4)
        self.block = 0

    def ack(self, _cpu, _access, _address, _size, mask, _context):
        self.write32(DMA, self.read32(DMA) & ~(15 if mask & 1 else mask))

    def start(self, wpm, pitch):
        struct.pack_into("<H", self.nor, 0x13032, pitch)
        self.menu(wpm, b"CWWPM")
        self.menu(1, b"CWDec")
        assert self.call("K10_CW_Active")
        self.block = 0

    def text(self):
        return bytes(self.cpu.mem_read(self.call("K10_CW_Text"), 39)).split(b"\0", 1)[0]

    def audio(self, pcm):
        bank = self.block % 2
        assert len(pcm) == BLOCK
        self.cpu.mem_write(self.read32(CH + 12) + 2 * bank * BLOCK, struct.pack("<96H", *pcm))
        self.write32(DMA, 2 if bank else 4)
        ticks = (self.block + 1) * 12 // 10 - self.block * 12 // 10
        for _ in range(ticks):
            self.call("SysTick_Handler")
        self.call("APP_Update")
        self.block += 1

    def restored(self):
        assert not self.call("K10_CW_Active") and not self.call("K10_Audio_Active")
        assert self.frequency == 14552500 and self.registers[0x47] == 0x6142 and not self.gate
        assert self.read32(ADC + 0x38) == 8 and self.read32(TIMER + 0x2c) == 77
        assert self.read32(CONFIG) == 0x4b and self.read32(CH) == 0


def waveform(wpm, hz, *, detuned=False):
    dit = 8000 * 1200 // (1000 * wpm)
    elapsed = 0
    pcm = []

    def append(on, length):
        nonlocal elapsed
        for index in range(elapsed, elapsed + length):
            phase = 2 * math.pi * index / 8000
            main = 330 * math.sin((hz + 200 if detuned else hz) * phase) if on else 0
            pcm.append(round(2000 + main + 28 * math.cos(1180 * phase)))
        elapsed += length

    append(False, 10 * dit + 73)
    for letter in MESSAGE:
        if letter == " ":
            append(False, 4 * dit)
        else:
            for symbol in letter:
                append(True, dit * (1 if symbol == "." else 3) + 7)
                append(False, dit - 7)
            append(False, 2 * dit)
    append(False, 2 * dit + BLOCK)
    return pcm


def verify(elf):
    for wpm, hz in ((8, 650), (20, 800), (35, 1500)):
        app = Decoder(elf)
        app.start(wpm, hz)
        assert app.frequency == 14552500 + hz // 10 and app.registers[0x47] == 0x6542
        assert not app.gate and app.registers[0x3f] == 0 and app.read32(ADC + 0x38) == 9
        pcm = waveform(wpm, hz)
        for index in range(0, len(pcm) - BLOCK + 1, BLOCK):
            app.audio(pcm[index:index + BLOCK])
        assert app.text() == b"CQ SOS1?", (wpm, hz, app.text())
        assert any("CQ SOS1?" in line for line in app.visible_text())
        app.set_value("gScreenToDisplay", 0)
        app.call("APP_Update")
        app.restored()

    app = Decoder(elf)
    app.start(20, 650)
    pcm = waveform(20, 650, detuned=True)
    for index in range(0, len(pcm) - BLOCK + 1, BLOCK):
        app.audio(pcm[index:index + BLOCK])
    assert not app.text()
    app.write32(DMA, 6)
    app.call("APP_Update")
    app.restored()
    assert "DMA OVERRUN" in app.visible_text()

    app.start(20, 800)
    for _ in range(10):
        app.call("SysTick_Handler")
    app.call("APP_Update")
    app.restored()
    assert "ADC NO SAMPLES" in app.visible_text()

    app.start(20, 800)
    app.call("ProcessKey", 16, 1, 0)
    app.restored()

    app.write32(CH, 1)
    app.menu(1, b"CWDec")
    assert not app.call("K10_CW_Active") and app.read32(CH) == 1
    assert "ADC UNAVAILABLE" in app.visible_text()
    print("Resident CW: ADC replay at 8, 20 and 35 WPM, adjacent-tone rejection, panel and receiver restoration passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
