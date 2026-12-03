#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare the resident manual weather presets with stock Chinese 8.01.49."""

import argparse
from hashlib import sha256
from pathlib import Path
import struct
import sys

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R4, UC_ARM_REG_R6, UC_ARM_REG_R7

from replay_resident import BOOKMARK_BASE
from replay_resident_cps import model_nor_writes
from replay_resident_rx import CLOSE, OPEN, Receiver, fixture as receiver_fixture
from replay_resident_tx import Transceiver, tx_fixture

FIRST, LAST = 1006, 1015
SETTINGS = 0x200023d8
UP, DOWN, KEY_F, KEY_AB, VFO_MR = 11, 12, 15, 20, 21


class Radio(Receiver):
    def __init__(self, elf, nor):
        super().__init__(elf, bytearray(nor))
        self.cpu.mem_map(0x40000000, 0x30000)
        self.writes = model_nor_writes(self)
        self.ignore("AUDIO_PlayBeep")
        self.ignore("ST7565_BlitFullScreen")

    def key_event(self, key, pressed, held=False):
        self.call("ProcessKey", key, pressed, held, limit=5000000)
        self.tick()

    def press(self, key):
        self.key_event(key, True)
        self.key_event(key, False)

    def toggle(self):
        self.press(KEY_F)
        self.press(VFO_MR)

    def channel(self, side):
        return struct.unpack_from("<H", self.settings(), 2 * side)[0]

    def labels(self):
        labels = []

        def text(cpu, *_):
            address = cpu.reg_read(UC_ARM_REG_R0)
            labels.append(bytes(cpu.mem_read(address, 24)).split(b"\0")[0])

        address = self.symbols["UI_PrintStringSmallNormal"][0] & ~1
        hook = self.cpu.hook_add(UC_HOOK_CODE, text, begin=address, end=address)
        self.cpu.mem_write(0x40013008, struct.pack("<I", 3))  # SPI1 TXE and RXNE.
        self.call("UI_DisplayMain")
        self.cpu.hook_del(hook)
        return labels


def original_key(stock, code, press):
    stock.run(0x0800a04c, registers=((UC_ARM_REG_R0, code), (UC_ARM_REG_R1, press), (UC_ARM_REG_R2, 0)),
              max_instructions=3000000)
    if stock.uc.mem_read(0x200000dc, 1)[0]:
        side = stock.uc.mem_read(SETTINGS + 16, 1)[0]
        stock.run(0x0800eea0, registers=((UC_ARM_REG_R0, side), (UC_ARM_REG_R1, 2)), max_instructions=3000000)
        stock.uc.mem_write(0x200000dc, b"\0")


def compare(app, stock, runtime):
    state = stock.state()
    side = "AB".index(state["active"])
    assert app.settings()[13] == side
    for index, current in enumerate(struct.unpack("<2H", stock.uc.mem_read(SETTINGS, 4))):
        assert app.channel(index) == current, (index, app.channel(index), current)
    base = runtime + side * 124
    stock.writes.clear()
    stock.run(0x08006764, 0x080067c2, ((UC_ARM_REG_R6, base), (UC_ARM_REG_R7, base + 64),
                                     (UC_ARM_REG_R4, base + 96)))
    writes = dict(stock.writes)
    assert (writes[0x39] << 16 | writes[0x38]) == app.frequency == state["tuned_hz"] // 10
    if FIRST <= app.channel(side) <= LAST:
        vfo = app.value("gRxVfo")
        native_step, = struct.unpack("<H", stock.uc.mem_read(base + 96, 2))
        assert app.call("APP_SetFrequencyByStep", vfo, 1) == app.frequency + native_step == app.frequency + 2500
        assert app.call("RADIO_GetSquelchLevel", vfo) == stock.uc.mem_read(base + 23, 1)[0]
        assert app.registers[0x43] == 0x3028  # Wide FM.


def verify(elf, stock_path, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_startup_channels import RUNTIME, StockStartup, fixture

    raw = unpack_firmware(stock_path.read_bytes()).raw
    assert sha256(raw).hexdigest() == STOCK_HASH

    class Stock(StockStartup):
        def run(self, entry, *args, **kwargs):
            if entry == 0x0800eea0:
                kwargs["max_instructions"] = 3000000
            return super().run(entry, *args, **kwargs)

    def pair(nor):
        nor[0x13003] = 0
        original = Stock(raw)
        original.start(nor)
        app = Radio(elf, nor)
        compare(app, original, RUNTIME)
        return app, original

    for channel in range(FIRST, LAST + 1):
        for side in range(2):
            nor = fixture()
            nor[0x13000], nor[0x1300c] = side, 0
            struct.pack_into("<H", nor, BOOKMARK_BASE + 2 * side, channel)
            pair(nor)

    nor = fixture()
    nor[0x1300c] = 0
    struct.pack_into("<H", nor, BOOKMARK_BASE + 2, LAST)
    for key, stock_key in ((UP, 12), (DOWN, 13)):
        app, original = pair(nor)
        for _ in range(10):
            before = bytes(app.nor[BOOKMARK_BASE:BOOKMARK_BASE + 4096])
            original_key(original, stock_key, 1)
            app.key_event(key, True)
            compare(app, original, RUNTIME)
            assert app.nor[BOOKMARK_BASE:BOOKMARK_BASE + 4096] == before
            app.key_event(key, False)
            expected = bytearray(before)
            for offset in (2, 14):
                struct.pack_into("<H", expected, offset, app.channel(1))
            assert app.nor[BOOKMARK_BASE:BOOKMARK_BASE + 4096] == expected
        assert b"WX10" in app.labels()

    for number in (0, *range(1, 12), 99):
        app, original = pair(nor)
        original.uc.mem_write(0x200000e9, b"\1")
        for digit in f"{number:02d}":
            original_key(original, int(digit), 1)
            app.press(int(digit))
        compare(app, original, RUNTIME)

    app, original = pair(nor)
    for _ in range(2):
        original_key(original, 10, 1)
        app.press(KEY_AB)
        compare(app, original, RUNTIME)

    app, _ = pair(nor)
    app.key_event(DOWN, True)
    for _ in range(2):
        app.key_event(DOWN, True, True)
    assert not app.writes and app.channel(1) == FIRST + 2
    app.key_event(DOWN, False, True)
    assert struct.unpack_from("<H", app.nor, BOOKMARK_BASE + 14)[0] == FIRST + 2

    for start in (15, 1004, 1010):
        for bookmark in (1005, FIRST, LAST, 1016):
            scenario = bytearray(nor)
            struct.pack_into("<H", scenario, BOOKMARK_BASE + 2, start)
            struct.pack_into("<H", scenario, BOOKMARK_BASE + 14, bookmark)
            app, original = pair(scenario)
            for _ in range(2):
                original_key(original, 6, 0)
                app.toggle()
                compare(app, original, RUNTIME)
                assert struct.unpack_from("<H", app.nor, BOOKMARK_BASE + 2)[0] == app.channel(1)

    for case in ("empty_saved", "disabled_band", "wrap_last_slot", "all_slots_empty", "force_memory"):
        scenario = bytearray(nor)
        if case == "empty_saved":
            scenario[0x1100f] = 0xff
        elif case == "disabled_band":
            scenario[0x1c012] = 0
        elif case == "wrap_last_slot":
            struct.pack_into("<H", scenario, BOOKMARK_BASE + 10, 998)
        elif case == "all_slots_empty":
            scenario[0x11000:0x113e7] = b"\xff" * 999
        else:
            scenario[0x1900a] = 1
        app, original = pair(scenario)
        original_key(original, 6, 0)
        app.toggle()
        compare(app, original, RUNTIME)

    for level in (0, 1, 9, 10, 255):
        scenario = bytearray(nor)
        scenario[0x13001] = level
        pair(scenario)

    nor[0x20000:0x20200] = receiver_fixture()[0x20000:0x20200]
    app, _ = pair(nor)
    app.event(OPEN)
    app.tick(2)
    assert app.gate
    app.event(CLOSE)
    app.tick(3)
    assert not app.gate
    if "K10_TX_Active" in app.symbols:
        transmit = tx_fixture()
        struct.pack_into("<H", transmit, BOOKMARK_BASE, FIRST)
        tx = Transceiver(elf, transmit)
        tx.press()
        tx.no_pa()
        assert not tx.call("K10_TX_Active")
        tx.ptt(False)
        tx.tick(5)
        tx.select(0)
        tx.press()
        assert tx.pa_enabled
        tx.ptt(False)
        tx.tick(5)
        assert not tx.pa_enabled

    print("Stock weather: 20 A/B startups, 20 steps, 13 numeric entries, 24 mode switches, "
          "5 fallback policies and 5 squelch levels passed")
    print("Resident weather: live A/B switch, held-key NOR write coalescing, LCD label, carrier audio and PTT lockout passed")


if __name__ == "__main__":
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("elf", type=Path)
    args.add_argument("--stock", required=True, type=Path)
    args.add_argument("--research", required=True, type=Path)
    options = args.parse_args()
    verify(options.elf, options.stock, options.research)
