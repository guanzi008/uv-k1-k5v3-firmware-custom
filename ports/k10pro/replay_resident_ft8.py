#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay a GNSS-aligned FT8 audio slot through the resident ADC/DMA path."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_CODE

from replay_resident_audio import DMA, TIMER
from replay_resident_cw import Decoder
from replay_resident_gnss import GPS, RCC_APB2
from replay_resident_rx import GPIOC, IDR
from replay_resident_tx import TX, Transceiver, compare_stock_ptt, test_voice, tx_fixture


class Ft8(Decoder):
    def call(self, name, *args, limit=500000):
        if name == "APP_Update":
            limit = max(limit, 25000000)
        return super().call(name, *args, limit=limit)

    def status(self):
        pointer = self.call("K10_FT8_Status")
        return bytes(self.cpu.mem_read(pointer, 24)).split(b"\0", 1)[0].decode("gb2312")


def verify(elf, pcm):
    app = Ft8(elf)
    app.menu(196, "音频窗")  # Capture the full 1234 Hz signal in the 75 Hz window.
    assert app.call("K10_FT8_Bin") == 196
    app.menu(1, "收FT8")
    assert app.call("K10_FT8_Active") and app.call("K10_GNSS_Enabled")
    assert app.frequency == 14552500 and app.registers[0x47] == 0x6542 and not app.gate
    app.call("APP_Update")
    assert not app.call("K10_Audio_Active") and app.status() == "等待授时"
    app.feed("GPRMC,123529.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert not app.call("K10_Audio_Active")
    app.feed("GPRMC,123530.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.call("K10_Audio_Active") and app.status() == "采样中"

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

    assert not app.call("K10_Audio_Active") and app.status() == "译码成功", app.status()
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
    assert app.status() == "采样溢出" and not app.call("K10_Audio_Active")

    app.feed("GPRMC,123600.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.call("K10_Audio_Active")
    app.write32(GPIOC + IDR, 0)
    app.call("APP_Update")
    assert not app.call("K10_FT8_Active") and not app.call("K10_GNSS_Enabled")
    app.restored()
    print("Resident FT8: GNSS UTC slot, GJ0KYZ RK9AX MO05, DMA overrun and PTT restoration passed")


def verify_ptt(elf, nor_path):
    class Ft8Transceiver(Transceiver):
        menu = GPS.menu
        feed = GPS.feed
        write32 = Transceiver.write_word

    test_voice(elf)
    for capture in (False, True):
        app = Ft8Transceiver(elf, tx_fixture(nor_path=nor_path))
        app.cpu.mem_map(0xe000e000, 0x1000)
        app.set_value("SystemCoreClock", 48000000)
        app.ignore("SYSTICK_DelayUs")
        app.write_word(RCC_APB2, 1 << 9)  # ADC1 clock from board initialization.
        app.write_word(TIMER + 0x2c, 77)
        app.set_value("gScreenToDisplay", 1)
        app.menu(1, "收FT8")
        assert app.call("K10_FT8_Active")
        if capture:
            app.feed("GPRMC,123530.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
        assert bool(app.call("K10_Audio_Active")) == capture
        app.tick(5)
        app.ptt(True)
        app.tick(12)
        app.no_pa()
        assert not app.call("K10_FT8_Active") and not app.call("K10_Audio_Active")
        assert not app.call("K10_GNSS_Enabled") and app.value("gScreenToDisplay") == 0
        app.receive_restored()

        app.ptt(False)
        app.press()
        assert app.function == TX and app.pa_enabled and app.frequency == 14552500
        app.ptt(False)
        app.tick()
        app.receive_restored()
    print("Resident FT8 and PTT: FM/CW, waiting/capture cancellation, release/repress and receive restoration passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("pcm", type=Path)
    parser.add_argument("--tx", action="store_true")
    parser.add_argument("--nor", type=Path)
    parser.add_argument("--stock", type=Path)
    parser.add_argument("--research", type=Path)
    args = parser.parse_args()
    verify(args.elf, args.pcm)
    if args.tx:
        verify_ptt(args.elf, args.nor)
        if args.stock and args.research:
            compare_stock_ptt(args.elf, args.stock, args.research)
