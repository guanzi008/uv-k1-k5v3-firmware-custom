#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay the linked F4HWN receiver, including PF5/PF6/PF9 and PA6."""

import argparse
from collections import defaultdict, deque
import hashlib
from pathlib import Path
import struct
import sys

from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0

from replay_resident import ATTR_BASE, BOOKMARK_BASE, RELOAD, Resident, put_record

GPIOA = 0x50000000
GPIOC = 0x50000800
GPIOF = 0x50001400
SET, CLEAR, IDR = 0x18, 0x28, 0x10
SCK, DATA, CS = 1 << 5, 1 << 6, 1 << 9
AUDIO_GATE = 1 << 6
OPEN, CLOSE = 1 << 2, 1 << 3
CTCSS_FOUND, CTCSS_LOST, DCS_FOUND = 1 << 6, 1 << 7, 1 << 8
FOREGROUND, MONITOR, INCOMING, RECEIVE, POWER_SAVE = 0, 2, 3, 4, 5
CALIBRATION, ROW_BYTES = 0x20000, 24
THRESHOLDS = (0x4d, 0x4e, 0x4f, 0x78)


class Receiver(Resident):
    def __init__(self, elf, nor, *, chip_id=0x4829):
        super().__init__(elf, nor)
        cpu = self.cpu
        cpu.mem_map(GPIOA, 0x2000)
        cpu.mem_write(GPIOC + IDR, struct.pack("<I", 1 << 13))  # PTT released.
        cpu.mem_write(GPIOF, struct.pack("<I", (1 << 10) | (1 << 12) | (1 << 18)))
        self.pins = CS | DATA | SCK
        self.gate = False
        self.gate_history = []
        self.bits = self.word = self.samples = 0
        self.chip_id = chip_id
        self.registers = defaultdict(int, {0: chip_id})
        self.pending = defaultdict(deque)
        self.rf_writes = []
        self.rf_reads = []
        cpu.hook_add(UC_HOOK_MEM_WRITE, self.port_f_write, begin=GPIOF + SET, end=GPIOF + CLEAR)
        cpu.hook_add(UC_HOOK_MEM_READ, self.sdio_read, begin=GPIOF + IDR, end=GPIOF + IDR)
        cpu.hook_add(UC_HOOK_MEM_WRITE, self.gate_write, begin=GPIOA + SET, end=GPIOA + CLEAR)

        # Keep the firmware's scan, command selection and receive state machine.
        # The waits and unrelated panel output do not need timing or LCD models.
        for name in ("SYSTEM_DelayMs", "BACKLIGHT_Update", "GUI_DisplayScreen", "UI_DisplayStatus",
                     "UART_IsCommandAvailable"):
            self.ignore(name)
        self.key = 19  # KEY_INVALID.
        self.ignore("KEYBOARD_Poll", lambda: self.key)
        self.call("BK4819_Init")
        self.defaults()
        self.call("RADIO_ConfigureChannel", 0, RELOAD)
        self.call("RADIO_ConfigureChannel", 1, RELOAD)
        self.call("RADIO_SelectVfos")
        self.call("RADIO_SetupRegisters", 1)

    def ignore(self, name, result=0):
        if name not in self.symbols:
            return
        address = self.symbols[name][0] & ~1

        def stub(cpu, _address, _size, _context):
            cpu.reg_write(UC_ARM_REG_R0, result() if callable(result) else result)
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

        self.cpu.hook_add(UC_HOOK_CODE, stub, begin=address, end=address)

    def value(self, name):
        address, size = self.symbols[name]
        return int.from_bytes(self.cpu.mem_read(address, size), "little")

    def set_value(self, name, value):
        address, size = self.symbols[name]
        self.cpu.mem_write(address, (value & ((1 << (size * 8)) - 1)).to_bytes(size, "little"))

    def check_rf_write(self, reg, value):
        assert not (reg == 0x30 and value != 0x0302 and value & 0x000e)
        assert not (reg == 0x36 and value & 0xff80)
        assert not (reg == 0x33 and value & 0x0020)

    def port_f_write(self, cpu, _access, address, _size, value, _context):
        if address not in (GPIOF + SET, GPIOF + CLEAR):
            return

        old_pins = self.pins
        self.pins = self.pins | value if address == GPIOF + SET else self.pins & ~value
        if old_pins & CS and not self.pins & CS:
            self.bits = self.word = self.samples = 0
        if not old_pins & CS and self.pins & CS:
            assert self.bits == 24, self.bits
            if self.command & 0x80:
                assert self.samples == 16
            else:
                reg, result = self.command, self.word
                self.check_rf_write(reg, result)
                self.registers[reg] = result
                self.rf_writes.append((reg, result))
            return

        if self.pins & CS or old_pins & SCK or not self.pins & SCK:
            return
        self.bits += 1
        data_mode = struct.unpack("<I", cpu.mem_read(GPIOF, 4))[0] >> 12 & 3
        if self.bits <= 8 or not self.command & 0x80:
            assert data_mode == 1
            self.word = (self.word << 1) | bool(self.pins & DATA)
        else:
            assert data_mode == 0
        if self.bits == 8:
            self.command, self.word = self.word, 0
            if self.command & 0x80:
                reg = self.command & 0x7f
                default = self.chip_id if reg == 0 else self.registers[reg]
                self.reply = self.pending[reg].popleft() if self.pending[reg] else default
                self.rf_reads.append(reg)

    def sdio_read(self, cpu, _access, address, _size, _value, _context):
        assert not self.pins & CS and self.pins & SCK and self.command & 0x80
        assert 9 <= self.bits <= 24 and self.bits == 9 + self.samples
        bit = (self.reply >> (15 - self.samples)) & 1
        self.samples += 1
        cpu.mem_write(address, struct.pack("<I", DATA if bit else 0))

    def gate_write(self, _cpu, _access, address, _size, value, _context):
        if value & AUDIO_GATE and address in (GPIOA + SET, GPIOA + CLEAR):
            self.gate = address == GPIOA + SET
            self.gate_history.append(self.gate)

    @property
    def function(self):
        return self.value("gCurrentFunction")

    @property
    def frequency(self):
        return self.registers[0x38] | (self.registers[0x39] << 16)

    def select(self, channel):
        address, _ = self.symbols["gEeprom"]
        self.cpu.mem_write(address, struct.pack("<H", channel))
        self.call("RADIO_ConfigureChannel", 0, RELOAD)
        self.call("RADIO_SelectVfos")
        self.call("RADIO_SetupRegisters", 1)

    def tick(self, times=1):
        for _ in range(times):
            self.call("APP_TimeSlice10ms")
            self.call("APP_Update")

    def event(self, events, *, status=1, dcs_status=None):
        self.pending[0x0c].append(status)
        self.pending[0x02].append(events)
        if dcs_status is not None:
            self.pending[0x0c].append(dcs_status)
        self.tick()
        assert not any(self.pending.values())


def fixture():
    nor = bytearray(b"\xff" * 0x20200)
    struct.pack_into("<6H", nor, BOOKMARK_BASE, 0, 1, 1001, 1004, 0, 1)
    for band in range(7):
        address = CALIBRATION + ROW_BYTES * band
        nor[address:address + 12] = bytes([90 + band, 3, 84 + band, 2, 240, 9, 120, 4, 21, 4, 18, 6])
    set_record(nor, 0, 14552500, band=2, level=4)
    set_record(nor, 1, 43507500, band=5, level=5, tone_type=1, tone=885)
    set_record(nor, 2, 43322500, band=5, level=0, tone_type=3, tone=19)
    return nor


def set_record(nor, channel, frequency, *, band, level, tone_type=0, tone=0, mode=0, narrow=0):
    addr = channel * 64
    put_record(nor, addr, frequency)
    nor[ATTR_BASE + channel] = band
    nor[addr + 0x0a] = tone_type
    nor[addr + 0x0d] = narrow
    nor[addr + 0x15] = mode
    nor[addr + 0x16] = 32
    nor[addr + 0x17] = level
    struct.pack_into("<I", nor, addr + 0x28, tone)


def verify(elf):
    nor = fixture()
    app = Receiver(elf, nor)
    assert (0x33, 0x8000) in app.rf_writes and all(value != 0x9000 for reg, value in app.rf_writes if reg == 0x33)
    assert app.frequency == 14552500 and app.registers[0x33] & 0x0c == 4
    assert (CALIBRATION + 2 * ROW_BYTES, 12) in app.reads
    assert [app.registers[reg] for reg in THRESHOLDS] == [0xa021, 0x6f24, 0x7f0b, 0x655c]
    assert app.registers[0x43] == 0x3028 and app.registers[0x3f] == 0x00cc

    app.call("BK4819_WriteRegister", 0x33, app.registers[0x33] | 3)
    app.event(OPEN)
    assert app.function == INCOMING and not app.gate and app.registers[0x33] & 0x10
    app.tick()
    assert app.function == RECEIVE and app.gate
    app.event(CLOSE, status=3)
    assert app.function == RECEIVE and app.gate
    app.event(CLOSE)
    assert app.function == FOREGROUND and not app.gate and not app.registers[0x33] & 0x10

    app.select(1)
    assert app.frequency == 43507500 and app.registers[0x33] & 0x0c == 8
    assert app.registers[0x33] & 3 == 3
    assert app.registers[0x3f] == 0x04cc and (0x07, 1827) in app.rf_writes
    app.event(OPEN)
    app.tick()
    assert not app.gate and app.registers[0x33] & 0x10
    app.event(CTCSS_FOUND)
    app.tick()
    assert app.function == RECEIVE and app.gate
    app.event(CTCSS_LOST)
    app.tick(99)
    assert app.gate
    app.tick()
    assert app.function == FOREGROUND and not app.gate

    app.select(2)
    assert [app.registers[reg] for reg in THRESHOLDS] == [0xa0ff, 0x6fff, 0x7f7f, 0]
    assert app.registers[0x3f] == 0x03cc
    assert (0x08, 0x07ec) in app.rf_writes and app.registers[0x08] == 0x809c
    app.event(OPEN | DCS_FOUND, dcs_status=0)
    app.tick()
    assert not app.gate
    app.event(DCS_FOUND, dcs_status=0x4000)
    app.tick()
    assert app.gate
    app.pending[0x0c].append(0xffff)
    app.call("APP_TimeSlice10ms")
    assert not app.gate and not app.call("K10_RX_IsTuned")
    app.call("APP_Update")
    assert app.function == FOREGROUND and not app.gate

    app.select(0)
    app.event(0)
    app.pending[0x02].append(OPEN)
    app.tick(17)
    assert not app.gate and app.pending[0x02]
    app.tick(2)
    assert app.gate and not app.pending[0x02]
    first_write = len(app.rf_writes)
    app.pending[0x0c].extend([1, 1, 1, 0])
    app.select(1)
    assert app.rf_writes[first_write:].count((0x02, 0)) == 3
    assert not app.gate and not app.registers[0x33] & 0x10
    app.event(OPEN | CLOSE)
    app.tick()
    assert not app.gate and not app.registers[0x33] & 0x10

    app.call("FUNCTION_Select", POWER_SAVE)
    assert not app.registers[0x3f] and not app.registers[0x30] and not app.gate
    app.call("FUNCTION_Select", FOREGROUND)
    assert app.frequency == 43507500 and app.registers[0x3f] == 0x04cc

    app.pending[0x38].append(0xffff)
    app.select(0)
    assert not app.call("K10_RX_IsTuned") and not app.registers[0x30] and not app.gate
    first_write = len(app.rf_writes)
    app.pending[0x0c].extend([1] * 9)
    app.select(0)
    assert app.rf_writes[first_write:].count((0x02, 0)) == 8
    assert app.call("K10_RX_IsTuned") and not app.registers[0x3f] and not app.gate
    nor[CALIBRATION + 2 * ROW_BYTES:CALIBRATION + 2 * ROW_BYTES + 12] = b"\xff" * 12
    app.select(0)
    assert app.call("K10_RX_IsTuned") and not app.registers[0x3f]
    app.call("ACTION_Monitor")
    assert app.function == MONITOR and app.gate
    app.pending[0x0c].append(0xffff)
    app.tick()
    assert app.function == FOREGROUND and not app.gate

    no_chip = Receiver(elf, nor, chip_id=0xffff)
    assert not no_chip.rf_writes and not no_chip.call("K10_RX_IsTuned") and not any(no_chip.gate_history)
    print("Resident ARM RX: serial edge, VHF/UHF, tone gate, timed IRQ retry, sleep/wake, and RX failure paths passed")

    app = Receiver(elf, fixture())
    app.call("MAIN_ProcessKeys", 14, 1, 1)  # Long STAR starts the F4HWN memory scan.
    assert app.value("gScanStateDir") and app.value("gNextMrChannel") == 1
    app.event(OPEN)
    app.tick()
    assert app.function == FOREGROUND and not app.gate
    app.event(CTCSS_FOUND)
    app.tick()
    assert app.function == INCOMING and not app.gate
    app.set_value("gScheduleScanListen", 1)  # The existing scan dwell has elapsed.
    app.call("APP_Update")
    assert app.function == RECEIVE and app.gate and app.value("gScanKeepResult")
    app.event(CLOSE)
    assert app.function == FOREGROUND and not app.gate and app.value("gScanStateDir")
    print("Resident ARM RX: F4HWN scan waits for the expected tone and its dwell before opening PA6")

    nor = fixture()
    set_record(nor, 0, 14552500, band=2, level=4, tone_type=1, tone=901)
    app = Receiver(elf, nor)
    assert (0x07, 1860) in app.rf_writes and app.registers[0x3f] == 0x04cc
    app.event(OPEN | CTCSS_FOUND)
    app.tick()
    assert app.gate and app.function == RECEIVE
    app.event(1 << 10)
    assert not app.gate and app.function == RECEIVE and app.registers[0x33] & 0x10
    app.tick(39)
    assert not app.gate and app.function == RECEIVE
    app.tick()
    assert app.function == FOREGROUND and not app.registers[0x33] & 0x10

    for kind, code, profile in ((4, 0x7fffff, 0x8020), (5, 0xabcd12, 0x8820)):
        set_record(nor, 0, 14552500, band=2, level=4, tone_type=kind, tone=code)
        app.rf_writes.clear()
        app.select(0)
        assert app.registers[0x51] == profile and app.registers[0x3f] == 0x03cc
        assert (0x08, code & 0xfff) in app.rf_writes and app.registers[0x08] == 0x8000 | code >> 12
        app.event(OPEN)
        app.tick()
        assert not app.gate
        app.event(DCS_FOUND, dcs_status=0x4000)
        app.tick()
        assert app.gate
    set_record(nor, 0, 14552500, band=2, level=4, tone_type=4, tone=0x800000)
    app.select(0)
    assert app.registers[0x3f] == 0x00cc
    print("Resident ARM RX: custom CTCSS, raw 23/24-bit DCS, bounds and 400 ms tail mute passed")

    nor = fixture()
    nor[0x13010] = 1
    app = Receiver(elf, nor)
    af, gain, tone, pitch = (app.registers[reg] for reg in (0x47, 0x50, 0x70, 0x71))
    app.call("AUDIO_PlayBeep", 1)  # Normal 1000 Hz keypad tone.
    app.tick()
    assert not app.gate
    app.tick()
    assert app.gate and app.registers[0x30] == 0x0302 and app.registers[0x71] == 10324
    app.tick(6)
    assert app.registers[0x50] == 0x3b18
    app.tick(8)
    assert not app.gate and app.registers[0x30] == 0xbff1
    assert (af, gain, tone, pitch) == tuple(app.registers[reg] for reg in (0x47, 0x50, 0x70, 0x71))
    app.call("AUDIO_PlayBeep", 2)
    app.tick(2)
    assert app.registers[0x71] == 5162 and app.gate
    app.event(OPEN)
    assert app.registers[0x30] == 0xbff1 and not app.gate
    app.tick()
    assert app.gate and app.function == RECEIVE
    print("Resident ARM RX: safe local DAC tones and carrier preemption passed")


def compare_stock(elf, stock, research, nor_path):
    # Reuse the research repository's exact stock loader and instruction replay.
    sys.path.insert(0, str(research / "v7" / "tools"))
    from compare_stock import STOCK_HASH, Stock
    from fwtool import unpack_firmware
    from replay_squelch import FREQUENCIES, StockSquelch

    raw = unpack_firmware(stock.read_bytes()).raw
    assert hashlib.sha256(raw).hexdigest() == STOCK_HASH
    sources = [fixture()]
    if nor_path is not None:
        archived = nor_path.read_bytes()
        end = CALIBRATION + 7 * ROW_BYTES
        assert len(archived) >= end, "NOR snapshot is missing calibration bytes"
        source = fixture()
        source[CALIBRATION:end] = archived[CALIBRATION:end]
        sources.append(source)
    samples = 0
    for source in sources:
        reference = StockSquelch(raw)
        reference.nor = source
        app = Receiver(elf, source)
        for hz in FREQUENCIES:
            for level in (*range(11), 255):
                set_record(source, 0, 43507500, band=5, level=level)
                app.select(0)
                # Exercise out-of-table calibration too, using a live VFO frequency.
                app.cpu.mem_write(app.value("gRxVfo"), struct.pack("<I", hz // 10))
                app.reads.clear()
                app.call("RADIO_SetupRegisters", 1)
                expected = dict(reference.profile(hz, level))
                assert app.frequency == hz // 10
                for reg in THRESHOLDS:
                    assert app.registers[reg] == expected[reg], (hz, level, reg, app.registers[reg], expected[reg])
                observed = [(offset, count) for offset, count in app.reads
                            if CALIBRATION <= offset < CALIBRATION + 7 * ROW_BYTES]
                if level == 0:
                    assert not observed
                else:
                    assert observed == [(reference.reads[0][0], 12)]
                samples += 1

    reference = Stock(raw)
    source = fixture()
    app = Receiver(elf, source)
    for mode in (0, 1, 2):
        for narrow in (0, 1, 255):
            set_record(source, 0, 14552500, band=2, level=4, mode=mode, narrow=narrow)
            app.registers[0x31] = 0x9e7f
            app.select(0)
            expected = reference.receive_profile(mode, narrow, 0x9e7f)
            for reg in (0x31, 0x42, 0x43, 0x2a, 0x2b, 0x2f, 0x3d, 0x47):
                assert app.registers[reg] == expected[reg], (mode, narrow, reg, app.registers[reg], expected[reg])
    for pitch in (0, 399, 400, 799, 800, 955, 1500, 1501, 65535):
        set_record(source, 0, 14552500, band=2, level=4, mode=3)
        struct.pack_into("<H", source, 0x13032, pitch)
        app.select(0)
        reference.load_cw_offset(pitch)
        assert app.frequency * 10 == reference.tuned_hz(145525000, 3)
        assert app.registers[0x3d] == 0 and app.registers[0x47] == 0x6542
    print(f"CHI 8.01.49 instruction comparison: {samples} squelch, 9 receive profiles and 9 CW pitch cases")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="K10Pro ELF built with ENABLE_LTO=OFF")
    parser.add_argument("--stock", type=Path, help="Optional archived CHI 8.01.49 upgrade container")
    parser.add_argument("--nor", type=Path, help="Optional archived NOR snapshot for stock calibration comparison")
    parser.add_argument("--research", type=Path, default=Path(__file__).resolve().parents[3] / "uv-k10pro-firmware",
                        help="Path to the original firmware research repository")
    args = parser.parse_args()
    verify(args.elf)
    if args.stock is not None:
        compare_stock(args.elf, args.stock, args.research, args.nor)
