#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay K10 Pro selective-call interrupts, audio qualification and panel output."""

import argparse
import hashlib
from pathlib import Path
import struct
import sys

from unicorn.arm_const import UC_ARM_REG_R0

from replay_resident_gnss import GPS
from replay_resident_rx import CLOSE, CTCSS_FOUND, FOREGROUND, OPEN, RECEIVE, Receiver, fixture

SYMBOL = 1 << 11
DTMF = "0123456789ABCD*#"
FIVE = "0123456789ABCDE"
COEFFICIENTS = bytes((111, 107, 103, 98, 80, 71, 58, 44, 65, 55, 37, 23, 228, 203, 181, 159))


class SignalReceiver(Receiver):
    def __init__(self, elf, nor):
        super().__init__(elf, nor)
        self.cpu.mem_map(0x40000000, 0x30000)
        self.cpu.mem_map(0xe000e000, 0x1000)
        self.cpu.mem_write(0x40013008, struct.pack("<I", 3))  # LCD SPI TXE and RXNE.
        self.ignore("ST7565_BlitFullScreen")
        self.ignore("ST7565_ContrastAndInv")
        self.ignore("ST7565_FixInterfGlitch")
        self.ignore("SYSTICK_DelayUs")
        self.ignore("BOARD_ADC_GetBatteryInfo")

    def tick(self, times=1):
        for _ in range(times):
            self.call("SysTick_Handler")
            super().tick()

    def symbol(self, value, *, five=False):
        code = (FIVE if five else DTMF).index(value) if isinstance(value, str) else value
        self.registers[0x0b] = code << 8 | 0xf0
        self.event(SYMBOL)

    def string(self, function):
        return bytes(self.cpu.mem_read(self.call(function), 17)).split(b"\0", 1)[0]

    def text(self):
        return self.string("K10_SIGNAL_Text")

    def prefix(self):
        return self.string("K10_SIGNAL_Prefix")

    def coefficients(self):
        values = [value for reg, value in self.rf_writes if reg == 9][-(15 if self.registers[0x21] == 0x06fd else 16):]
        assert [value >> 12 for value in values] == list(range(len(values)))
        return bytes(value & 255 for value in values)


def signaling_fixture(*, five=False, tone=0, force=False, hold=2, response=0):
    nor = fixture()
    nor[0x13], nor[0x3c] = 1, five
    nor[0x0a] = tone
    if tone:
        struct.pack_into("<I", nor, 0x28, 885)
    nor[0x1302c] = response
    nor[0x13040], nor[0x13050], nor[0x13052] = ord("*"), ord("E"), 0
    nor[0x13060:0x13066] = b"A\0A\0" + bytes((hold, hold))
    nor[0x13078:0x1307b] = b"123"
    nor[0x13080:0x13083] = b"123"
    nor[0x19002] = force
    return nor


def check_profiles(elf):
    for five, expected in ((False, (0x06d8, 0x8c7e)), (True, (0x06fd, 0x8c2e))):
        for modulation in range(4):
            for enable, force in ((0, 0), (1, 0), (0, 1), (2, 2)):
                nor = signaling_fixture(five=five, force=force)
                nor[0x13], nor[0x15] = enable, modulation
                app = SignalReceiver(elf, nor)
                active = force == 1 or enable == 1 and modulation == 0
                assert bool(app.registers[0x3f] & SYMBOL) == active
                assert app.registers[0x24] == (expected[1] if active else 0)
                if active:
                    assert app.registers[0x21] == expected[0]
                    if not five:
                        assert app.coefficients() == COEFFICIENTS
    nor = signaling_fixture(five=True)
    app = SignalReceiver(elf, nor)
    preset = app.coefficients()
    for profile in range(1, 5):
        nor[0x13052] = profile
        app.select(0)
        assert app.coefficients() != preset
    nor[0x13052] = 5
    struct.pack_into("<15H", nor, 0x130d8, 349, *range(800, 814))
    app.select(0)
    assert app.coefficients() == preset

    GPS.menu(app, 1, b"RxCode")
    app.call("RADIO_SetupRegisters", 1)
    assert app.registers[0x24] == 0x8c7e and app.coefficients() == COEFFICIENTS
    GPS.menu(app, 0, b"RxCode")
    app.call("RADIO_SetupRegisters", 1)
    assert app.registers[0x24] == 0 and not app.registers[0x3f] & SYMBOL


def check_stream(elf):
    app = SignalReceiver(elf, signaling_fixture())
    for value in "0123456789ABCD*#234":
        app.symbol(value)
    assert app.text() == b"3456789ABCD*#234"
    app.registers[0x0b] = 0xffff
    app.event(SYMBOL)
    assert app.text() == b"3456789ABCD*#234"
    app.set_value("gGlobalSysTickCounter", 248)
    app.tick()
    assert app.text()
    app.tick()
    assert not app.text()

    app = SignalReceiver(elf, signaling_fixture(five=True))
    for value in (1, 1, 14, 15, 2, 14, 3):
        app.symbol(value, five=True)
    assert app.prefix() == b"5T " and app.text() == b"11223"
    app.select(1)
    assert not app.text()


def check_calls(elf):
    for five, tone, force, address, caller, allowed in (
        (False, 0, False, "123", "456", True),
        (False, 1, False, "123", "456", True),
        (False, 0, False, "1A3", "456", True),
        (False, 0, False, "923", "456", False),
        (False, 0, True, "123", "456", False),
        (False, 0, False, "123", "4AB", False),
        (True, 0, False, "123", "455", True),
        (True, 1, False, "A23", "456", True),
        (True, 0, True, "123", "456", False),
    ):
        nor = signaling_fixture(five=five, tone=tone, force=force)
        app = SignalReceiver(elf, nor)
        app.event(OPEN)
        app.tick()
        assert not app.gate and app.registers[0x33] & 0x10
        message = address + ("" if five else "*") + ("45E" if caller == "455" else caller)
        for value in message:
            app.symbol(value, five=five)
        if tone:
            assert not app.gate
            app.event(CTCSS_FOUND)
        app.tick()
        assert app.gate == allowed
        if allowed:
            assert app.prefix() == b"CALL " and app.text() == caller.encode()
        app.event(CLOSE)
        assert not app.gate and app.function == FOREGROUND
        if allowed:
            app.set_value("gGlobalSysTickCounter", 248)
            app.tick()
            assert app.prefix() == b"CALL "
            app.tick()
            assert app.prefix() != b"CALL "

    nor = signaling_fixture(tone=1)
    nor[64 + 0x13] = 1
    app = SignalReceiver(elf, nor)
    app.call("MAIN_ProcessKeys", 14, 1, 1)
    assert app.value("gScanStateDir") and app.value("gNextMrChannel") == 1
    app.event(OPEN)
    assert not app.gate
    app.event(CTCSS_FOUND)
    app.set_value("gScheduleScanListen", 1)
    app.call("APP_Update")
    assert app.gate and app.function == RECEIVE
    assert app.prefix() == b"DTMF "


def check_ring_and_panel(elf):
    nor = signaling_fixture(hold=8, response=1)
    nor.extend(b"\xff" * (0xa0000 - len(nor)))
    name = "呼叫".encode("gb2312")
    address = 0x1a000 + 15 * 24
    nor[address:address + len(name)] = name
    nor[address + 16:address + 19] = b"456"
    for index in range(0, len(name), 2):
        glyph = 0x56c00 + 32 * ((name[index] - 0xa1) * 94 + name[index + 1] - 0xa1)
        nor[glyph:glyph + 32] = b"\x03" * 16 + b"\x00" * 16
    app = SignalReceiver(elf, nor)
    app.event(OPEN)
    for value in "123*456":
        app.symbol(value)
    app.tick()
    assert app.text() == name and app.gate
    app.call("UI_DisplayMain")
    assert any(address >= 0x56c00 and size == 32 for address, size in app.reads), app.reads
    app.call("APP_TimeSlice500ms")
    app.call("APP_TimeSlice500ms")
    assert not any(reg == 0x30 and value == 0x0302 for reg, value in app.rf_writes)
    app.event(CLOSE)
    for _ in range(3):
        app.call("APP_TimeSlice500ms")
    app.tick(4)
    assert app.gate and app.registers[0x30] == 0x0302 and app.registers[0x71] == 4542
    app.call("K10_SIGNAL_DismissRing")
    assert not app.gate and app.registers[0x30] == 0xbff1


def compare_frequencies(elf, stock_path, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_dtmf import Stock
    from replay_rx_tones import channel_input

    raw = unpack_firmware(stock_path.read_bytes()).raw
    assert hashlib.sha256(raw).hexdigest() == STOCK_HASH
    original = Stock(raw, channel_input(0, 0))
    nor = signaling_fixture(five=True)
    nor[0x13052] = 5
    app = SignalReceiver(elf, nor)
    for first in range(350, 3501, 15):
        frequencies = [min(3500, first + offset) for offset in range(15)]
        data = struct.pack("<15H", *frequencies)
        original.uc.mem_write(0x20001000, data)
        original.run(0x080189fc, registers=((UC_ARM_REG_R0, 0x20001000),), max_instructions=800000)
        nor[0x130d8:0x130d8 + 30] = data
        app.select(0)
        assert app.coefficients() == original.uc.mem_read(0x20001d78, 15), frequencies
    print("Resident five-tone coefficients match all 3151 frequencies in CHI 8.01.49")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--stock", type=Path)
    parser.add_argument("--research", type=Path)
    args = parser.parse_args()
    check_profiles(args.elf)
    check_stream(args.elf)
    check_calls(args.elf)
    check_ring_and_panel(args.elf)
    print("Resident signaling: 32 decoder profiles, DTMF/five-tone, carrier/CTCSS gate, scan and call display passed")
    if args.stock:
        compare_frequencies(args.elf, args.stock, args.research)
