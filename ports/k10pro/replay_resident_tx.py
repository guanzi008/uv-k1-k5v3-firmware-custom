#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Drive the resident panel and observe PC13, PB0 and the BK4829 transmit sequence."""

import argparse
from collections import deque
import hashlib
from pathlib import Path
import struct
import sys

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident import BAND_GROUPS, BAND_POLICY, INLINE_BANDS
from replay_resident_rx import CLOSE, CTCSS_FOUND, FOREGROUND, GPIOC, IDR, OPEN, RECEIVE, Receiver, fixture, set_record

TX = 1
PA = 0x20
VHF = 2
CAL = 0x200a8 + 16 * VHF
ADC = 0x40012400
PA_LOW = (70, 75, 85)


class Transceiver(Receiver):
    def __init__(self, elf, nor):
        self.release_on = None
        self.adc = deque()
        self.default_adc = 2400
        self.conversions = 0
        super().__init__(elf, nor)
        counter = "gGlobalSysTickCounter"
        if counter not in self.symbols:
            symbol, = (name for name in self.symbols if name.startswith(counter + ".lto_priv."))
            self.symbols[counter] = self.symbols[symbol]
        self.cpu.mem_map(0x40000000, 0x30000)
        self.write_word(ADC + 8, 1)
        self.write_word(ADC + 0x38, 8)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.adc_start, begin=ADC + 8, end=ADC + 8)
        self.ignore("SYSTICK_DelayUs")
        self.ignore("BACKLIGHT_TurnOn")
        self.ignore("BACKLIGHT_IsOn", 1)
        self.ignore("ST7565_ContrastAndInv")
        self.ignore("ST7565_FixInterfGlitch")
        self.ignore("ST7565_WriteByte")

    def write_word(self, address, value):
        self.cpu.mem_write(address, struct.pack("<I", value))

    def adc_start(self, _cpu, _access, _address, _size, value, _context):
        if value & (1 << 22):
            self.conversions += 1
            sample = self.adc.popleft() if self.adc else self.default_adc
            if sample is not None:
                self.write_word(ADC + 0x50, sample)
                self.write_word(ADC, 2)

    def check_rf_write(self, reg, value):
        if reg == 0x30 and value == 0xc1fe:
            assert not self.registers[0x33] & 0x40
            if self.pa_enabled:
                assert self.registers[0x30] == 0xc3fa and self.registers[0x36] & 0x80
            else:
                assert self.registers[0x36] == 0
        elif reg == 0x30 and value == 0xc3fa:
            assert self.pa_enabled and self.registers[0x36] & 0x80 and self.registers[0x50] == 0xbb18
        elif reg == 0x33 and value & PA:
            assert not value & 0x40 and self.registers[0x30] == 0xc1fe and self.registers[0x36] == 0
        elif reg == 0x36 and value & 0xff80:
            assert self.pa_enabled and self.registers[0x30] == 0xc1fe
        else:
            super().check_rf_write(reg, value)
        if (reg, value) == self.release_on:
            self.ptt(False)
            self.release_on = None

    @property
    def pa_enabled(self):
        return bool(self.registers[0x33] & PA)

    def ptt(self, pressed):
        self.write_word(GPIOC + IDR, 0 if pressed else 1 << 13)

    def tick(self, times=1):
        for _ in range(times):
            self.call("SysTick_Handler")
            super().tick()

    def press(self):
        self.tick(5)
        self.ptt(True)
        self.tick(5)

    def receive_restored(self, frequency=14552500):
        assert self.function == FOREGROUND and self.frequency == frequency
        assert not self.pa_enabled and self.registers[0x36] == 0x22 and self.registers[0x30] == 0xbff1

    def no_pa(self):
        assert not self.pa_enabled
        assert all(not (reg == 0x33 and value & PA or reg == 0x36 and value & 0xff80)
                   for reg, value in self.rf_writes)


def tx_fixture(*, vox=False, nor_path=None):
    nor = fixture()
    nor.extend(b"\xff" * (0x264000 - len(nor)))
    if nor_path:
        original = nor_path.read_bytes()
        nor[0x20000:0x20200] = original[0x20000:0x20200]
    else:
        nor[CAL:CAL + 10] = bytes((*PA_LOW, 100, 110, 130, 150, 180, 190, 63))
        struct.pack_into("<6H", nor, 0x20118, 1500, 2100, 2300, 2400, 2600, 2800)
        nor[0x20158:0x2015d] = bytes((5, 10, 15, 20, 25))
        struct.pack_into("<H", nor, 0x20128 + 2, 140)
        struct.pack_into("<H", nor, 0x20140 + 2, 120)
    nor[0x13000:0x13008] = bytes((0, 4, 1, 0, 0, vox, 1, 3))
    nor[0x19002] = 0
    nor[BAND_POLICY:BAND_POLICY + 3] = b"\0\0\0"
    nor[INLINE_BANDS + 8:INLINE_BANDS + 15] = b"\0\0\1\0\0\1\0"
    nor[0x1b000] = 1
    return nor


def test_voice(elf):
    nor = tx_fixture()
    nor[0x0b], nor[0x0c], nor[0x0d], nor[0x0f] = 1, 1, 1, 2
    struct.pack_into("<I", nor, 4, 60000)
    struct.pack_into("<I", nor, 0x2c, 951)
    app = Transceiver(elf, nor)
    app.ptt(True)
    app.tick(8)
    app.no_pa()
    app.ptt(False)
    app.tick(4)
    app.ptt(True)
    app.tick(8)
    app.no_pa()
    app.ptt(False)
    app.tick(5)
    app.ptt(True)
    app.tick(4)
    app.no_pa()
    app.adc.extend((2399, 2400, 2401, 2400))
    app.tick()
    assert app.function == TX and app.pa_enabled and app.frequency == 14612500
    assert not app.gate and app.registers[0x43] == 0x4048 and app.registers[0x7d] == 0xe954
    assert app.registers[0x36] == 0x4bbf and app.conversions == 4
    assert app.registers[0x51] == 0x9040 and app.registers[0x07] == 951 * 2065 // 1000
    assert app.registers[0x31] & 2 and app.registers[0x71] == 0x68dc + 1032
    start = len(app.rf_writes)
    app.ptt(False)
    app.call("APP_Update")
    assert app.rf_writes[start][0:2] == (0x36, 0)
    assert app.rf_writes[start + 1][0] == 0x33 and not app.rf_writes[start + 1][1] & PA
    app.receive_restored()
    app.ptt(True)
    app.tick(10)
    app.receive_restored()

    for mode in (1, 2, 3):
        nor = tx_fixture()
        nor[0x15] = mode
        app = Transceiver(elf, nor)
        app.press()
        if mode == 3:
            assert app.function == TX and app.registers[0x50] == 0xbb18 and app.registers[0x51] == 0
            assert app.frequency == 14552500
            app.ptt(False)
            app.tick()
            app.receive_restored(14552580)
        else:
            app.no_pa()


def test_interlocks(elf):
    nor = tx_fixture()
    nor[0x0a] = 1
    struct.pack_into("<I", nor, 0x28, 885)
    nor[0x11] = 1
    app = Transceiver(elf, nor)
    app.event(OPEN)
    assert not app.gate
    app.press()
    app.no_pa()
    app.event(CLOSE)
    app.tick(7)
    app.no_pa()
    app.ptt(False)
    app.press()
    assert app.function == TX
    app.ptt(False)
    app.tick()
    app.event(OPEN | CTCSS_FOUND)
    app.tick()
    assert app.function == RECEIVE and app.gate

    for address, value in [(INLINE_BANDS + 8 + VHF, 0), (CAL, 0xff), (BAND_POLICY, 0xff),
                           (BAND_POLICY + 1, 8), (BAND_POLICY + 2, 0xff), (0x20118, 0),
                           (0x0b, 0xff)]:
        nor = tx_fixture()
        if address == 0x20118:
            nor[address:address + 2] = b"\0\0"
        else:
            nor[address] = value
        app = Transceiver(elf, nor)
        app.press()
        app.no_pa()

    for adc in (1500, 2801, None):
        app = Transceiver(elf, tx_fixture())
        app.default_adc = adc
        app.press()
        app.no_pa()
        assert app.conversions <= 4
    app = Transceiver(elf, tx_fixture())
    app.set_value("cdc_acm_k10_open", 1)
    app.press()
    assert app.pa_enabled   # Idle USB does not reserve the transmitter.
    app.ptt(False)
    app.tick(5)
    app.press()
    assert app.pa_enabled
    app.set_value("cdc_acm_rx_total", 3)
    app.call("APP_Update")
    app.receive_restored()

    nor = tx_fixture()
    nor[0x260000] = 0x7a  # A foreign private area blocks writes, not stock RF.
    app = Transceiver(elf, nor)
    app.press()
    assert app.pa_enabled

    app = Transceiver(elf, tx_fixture())
    app.tick(5)
    app.pending[0x38].append(0xffff)
    app.ptt(True)
    app.tick(5)
    app.no_pa()
    app.receive_restored()
    for release_on in ((0x30, 0xc1fe), (0x33, 0x8024), (0x36, 0x4abf)):
        app = Transceiver(elf, tx_fixture())
        app.release_on = release_on
        app.press()
        assert app.release_on is None
        app.receive_restored()

    app = Transceiver(elf, tx_fixture())
    app.press()
    assert app.pa_enabled
    app.pending[0x36].append(0xffff)
    app.tick()
    app.receive_restored()
    app.tick(6)
    app.receive_restored()

    app = Transceiver(elf, tx_fixture())
    app.press()
    deadline = app.value("gGlobalSysTickCounter") + 6000
    app.set_value("gGlobalSysTickCounter", deadline - 2)
    app.tick()
    assert app.pa_enabled
    app.tick()
    app.receive_restored()
    app.tick(6)
    app.receive_restored()

    app = Transceiver(elf, tx_fixture())
    app.press()
    app.default_adc = 1400
    app.tick(49)
    assert app.pa_enabled
    app.tick()
    app.receive_restored()


def test_calibration(elf, nor_path):
    nor = tx_fixture(nor_path=nor_path)
    nor[BAND_POLICY:BAND_POLICY + 3] = b"\1\1\0"
    struct.pack_into("<I", nor, BAND_GROUPS, 0x5a5a9876)
    table = BAND_GROUPS + 16
    nor[table:table + 7] = b"\1" * 7
    nor[table + 8 + VHF] = 1
    struct.pack_into("<I", nor, table + 80 + 4 * VHF, 14400000)
    struct.pack_into("<I", nor, table + 112 + 4 * VHF, 14800000)
    for level in range(3):
        nor[0x10] = level
        for frequency in (14400000, 14600000, 14800000):
            struct.pack_into("<I", nor, 0, frequency)
            app = Transceiver(elf, nor)
            app.press()
            assert app.pa_enabled and app.frequency == frequency
            low, center, high = nor[CAL + 3 * level:CAL + 3 * level + 3]
            if frequency < 14600000:
                bias = low + int((center - low) * (frequency - 13600000) / 1000000)
            else:
                bias = center + int((high - center) * (frequency - 14600000) / 2799990)
            assert app.registers[0x36] == (bias << 8 | 0x80 | nor[CAL + 9])
    for frequency in (14399999, 14800001):
        struct.pack_into("<I", nor, 0, frequency)
        app = Transceiver(elf, nor)
        app.press()
        app.no_pa()
    struct.pack_into("<I", nor, 0, 14552500)
    struct.pack_into("<I", nor, table + 112 + 4 * VHF, 14300000)
    app = Transceiver(elf, nor)
    app.press()
    app.no_pa()


def test_vox(elf):
    app = Transceiver(elf, tx_fixture(vox=True))
    app.tick(5)
    assert app.registers[0x46] == 0x608c and app.registers[0x79] == 0x1878
    assert app.registers[0x3f] & 0x30 == 0x30
    app.event(0x10)
    app.tick(19)
    app.no_pa()
    app.event(0x20)
    app.no_pa()
    app.event(0x10)
    app.tick(19)
    assert not app.pa_enabled
    app.tick()
    assert app.function == TX and app.pa_enabled and app.registers[0x3f] == 0x30
    app.event(0x20)
    app.tick(98)
    assert app.pa_enabled
    app.tick()
    app.receive_restored()

    app.event(OPEN)
    app.event(0x10)
    app.tick(22)
    assert not app.pa_enabled
    app.event(CLOSE | 0x20)
    app.event(0x10)
    app.tick(20)
    assert app.pa_enabled
    app.pending[0x0c].append(0xffff)
    app.tick()
    app.receive_restored()
    app.event(0x10)
    app.tick(25)
    assert not app.pa_enabled
    app.event(0x20)
    app.event(0x10)
    app.tick(20)
    assert app.pa_enabled
    app.ptt(True)
    app.call("APP_Update")
    app.receive_restored()
    app.tick(5)
    assert app.pa_enabled and app.registers[0x3f] != 0x30


def set_signaling_times(nor):
    struct.pack_into("<8H", nor, 0x13068, 30, 30, 30, 30, 30, 30, 30, 0)
    struct.pack_into("<H", nor, 0x13042, 30)


def register_words(app, start, register):
    return [value for reg, value in app.rf_writes[start:] if reg == register]


def test_transmit_signals(elf):
    nor = tx_fixture()
    nor[0x14] = 3
    nor[0x13019:0x1301c] = b"\1\1\1"
    nor[0x1302b] = 1
    nor[0x13088:0x1308c] = b"1#5\0"
    nor[0x130a8:0x130ab] = b"AB\0"
    set_signaling_times(nor)
    app = Transceiver(elf, nor)
    app.press()
    assert app.pa_enabled and app.gate
    start = len(app.rf_writes)
    app.tick(5)
    assert not register_words(app, start, 0x71)
    app.tick(19)
    assert register_words(app, start, 0x71) == [7196, 9715, 7950]
    assert register_words(app, start, 0x72) == [12482, 15249, 13793]
    assert app.pa_enabled and not app.gate and app.registers[0x30] == 0xc1fe

    app.key = 1
    start = len(app.rf_writes)
    app.tick(7)
    assert not register_words(app, start, 0x71)
    app.tick()
    assert app.registers[0x30] == 0xc3fa and app.registers[0x71] == 7196
    assert app.registers[0x72] == 12482 and app.gate
    app.key = 19
    app.tick(3)
    assert app.registers[0x30] == 0xc1fe and not app.gate

    app.ptt(False)
    app.call("APP_Update")
    assert app.pa_enabled
    start = len(app.rf_writes)
    app.tick(90)
    assert register_words(app, start, 0x71) == [0x142a, 0x1c3b, 7196, 7950]
    assert 0x046f in register_words(app, start, 0x07)
    app.receive_restored()

    nor = tx_fixture()
    nor[0x13019] = 2
    nor[0x1301d] = 1
    app = Transceiver(elf, nor)
    app.press()
    app.tick(30)
    assert app.registers[0x71] == 0x3c7e
    app.tick(28)
    assert 0x3269 in register_words(app, 0, 0x71)
    assert app.registers[0x50] == 0x3b18 and not app.gate
    app.ptt(False)
    app.call("APP_Update")
    start = len(app.rf_writes)
    app.tick(30)
    assert register_words(app, start, 0x5f) == [0xf1a2, 0x7446, 0x61a4, 0x7071, 0x4e8a, 0xe044, 0xea84]
    app.receive_restored()

    nor = tx_fixture()
    nor[0x14], nor[0x3c] = 1, 1
    nor[0x13052] = 0
    nor[0x13098:0x1309d] = b"1112\0"
    set_signaling_times(nor)
    app = Transceiver(elf, nor)
    app.press()
    start = len(app.rf_writes)
    app.tick(45)
    three_tones = [round(hz * 10.32444) for hz in (741, 459, 741, 882)]
    assert register_words(app, start, 0x71) == three_tones
    assert not register_words(app, start, 0x72)
    app.ptt(False)
    app.tick()
    app.receive_restored()

    nor = tx_fixture()
    nor[0x0b] = 2
    struct.pack_into("<I", nor, 0x2c, 0o23)
    nor[0x13019:0x1301c] = b"\0\1\1"
    app = Transceiver(elf, nor)
    app.press()
    app.ptt(False)
    app.call("APP_Update")
    assert app.registers[0x52] == 0x828f and app.registers[0x51] == 0x8040
    app.ptt(True)
    app.call("APP_Update")
    app.receive_restored()


def test_auto_reply(elf):
    def receive_call(app, number, five):
        alphabet = "0123456789ABCDE" if five else "0123456789ABCD*#"
        app.tick(5)
        app.event(OPEN)
        for letter in number + ("" if five else "*") + "456":
            app.registers[0x0b] = alphabet.index(letter) << 8
            app.event(0x800)
        app.tick()
        assert app.gate and not app.pa_enabled

    for five, direct, connected in ((False, True, False), (True, True, False),
                                    (False, False, False), (False, True, True)):
        nor = tx_fixture()
        nor[0x13], nor[0x3c] = 1, five
        nor[0x1302c], nor[0x13040], nor[0x13052] = 2, ord("*"), 0
        nor[0x13064:0x13066] = b"\x05\x05"
        set_signaling_times(nor)
        app = Transceiver(elf, nor)
        receive_call(app, "123" if direct else "1A3", five)
        before = len(app.rf_writes)
        if connected:
            app.set_value("gSerialConfigCountDown_500ms", 1)
        app.event(CLOSE)
        if not direct or connected:
            app.no_pa()
            continue
        assert app.function == TX and app.pa_enabled and app.registers[0x50] == 0xbb18
        app.tick(100)
        app.receive_restored()
        expected = [7196] * 3 + [9715] + [7196] * 5
        if five:
            expected = [round(hz * 10.32444) for hz in (741, 882, 1023, 2151, 459, 2151, 459, 2151)]
        assert register_words(app, before, 0x71) == expected
        pointer = app.call("K10_SIGNAL_Text")
        assert bytes(app.cpu.mem_read(pointer, 4)) == b"456\0"


def compare_stock_ptt(elf, stock, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_voice_tx import FactoryTx, codeplug

    raw = unpack_firmware(stock.read_bytes()).raw
    assert hashlib.sha256(raw).hexdigest() == STOCK_HASH
    position = 22 * 64
    for scenario in ("fm", "cw", "frequency_lock", "low_battery", "busy_lock"):
        nor = codeplug()
        battery = 1500 if scenario == "low_battery" else 2100
        if scenario == "cw":
            nor[position + 21] = 3
        elif scenario == "frequency_lock":
            nor[0x1c018 + 5] = 0
        elif scenario == "busy_lock":
            nor[position + 17] = 1
        reference = FactoryTx(raw, nor, [battery] * 4)
        app = Transceiver(elf, nor)
        app.default_adc = battery
        if scenario == "busy_lock":
            reference.poll(OPEN)
            app.event(OPEN)
        expected = reference.press()
        assert expected == (scenario in ("fm", "cw")), scenario
        app.press()
        assert app.pa_enabled == expected, scenario
        if not expected:
            app.no_pa()
            continue
        for register in (0x38, 0x39, 0x43, 0x36, 0x50):
            assert app.registers[register] == reference.radio[register], (scenario, hex(register))
        reference.release()
        app.ptt(False)
        app.tick(50)
        assert not app.pa_enabled and not (reference.radio[0x33] & PA), scenario
    print("Stock CHI 8.01.49 and F4HWN: 5 PTT cases matched for FM/CW, band, battery and busy lock")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--nor", type=Path)
    parser.add_argument("--stock", type=Path)
    parser.add_argument("--research", type=Path)
    args = parser.parse_args()
    test_voice(args.elf)
    test_interlocks(args.elf)
    test_calibration(args.elf, args.nor)
    test_vox(args.elf)
    test_transmit_signals(args.elf)
    test_auto_reply(args.elf)
    if args.stock and args.research:
        compare_stock_ptt(args.elf, args.stock, args.research)
    print("Resident ARM TX: PTT and VOX, calibrated RF, interlock faults, timeout and receive restoration passed")
    print("Resident ARM signaling TX: DTMF and five-tone IDs, held-key dialing, call/Roger/tail and selective-call reply passed")
