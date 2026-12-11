#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay repeated K10 Pro radio use through keypad, tuner GPIO and NOR."""

import argparse
from concurrent.futures import ProcessPoolExecutor
import json
from pathlib import Path
import struct

from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE

from replay_resident_band_gpio import GPIOB, ROWS
from replay_resident_audio import ADC, CH, DMA
from replay_resident_cw import BLOCK
from replay_resident_ft8 import Ft8
from replay_resident_gnss import UART, UE
from replay_resident_rx import AUDIO_GATE, CLEAR, CLOSE, GPIOA, GPIOC, IDR, OPEN, SET
from replay_resident_ssb import PATCH, SIZE, SSB_UP, Radio, TunerBus

MAIN, MENU, FM_SCREEN = 0, 1, 3
MENU_KEY, UP, DOWN, EXIT, F, SK2, INVALID, VFO_MR, BAND = 10, 11, 12, 13, 15, 17, 19, 21, 22
SI_FM, LW_AM, MW_AM, SW_AM, LSB, USB, BK_FM = range(1, 8)
GROUPS = ((BK_FM, 10640), (LSB, 150), (MW_AM, 1125), (SW_AM, 11660))
COLUMNS = ((GPIOB, 15), (GPIOB, 14), (GPIOB, 13), (GPIOB, 12), (GPIOA, 8))
KEYS = (
    (MENU_KEY, 1, 4, 7, 20),
    (UP, 2, 5, 8, VFO_MR),
    (DOWN, 3, 6, 9, INVALID),
    (EXIT, 14, 0, F, BAND),
)
CONTACTS = {key: (row, column) for row, keys in zip(ROWS, KEYS, strict=True)
            for column, key in zip(COLUMNS, keys, strict=True)}
CONTACTS[SK2] = (None, (GPIOB, 14))
SPI1_SR = 0x40013008
SILENCE = struct.pack("<H", 2048) * BLOCK


class BothTuners(TunerBus):
    def __init__(self, radio, fault):
        super().__init__(radio, fault)
        self.bk_powered = self.bk_tuning = self.bk_tuned = self.si_tuned = False
        self.bk_frequency = 0
        self.bk_polls = 0
        self.bk_registers = {}
        self.trace = []

    def command(self, packet):
        super().command(packet)
        if packet[0] in (0x01, 0x11, 0x20, 0x40):
            self.si_tuned = False
        elif packet in (b"\x22\x01", b"\x42\x01"):
            self.si_tuned = True
        self.trace.append(("si", packet.hex()))

    def acknowledge(self):
        if self.frame[0] != 0x80:
            return super().acknowledge()
        assert self.radio.registers[0x33] & 4
        if len(self.frame) == 2 and self.frame[1] & 1:
            register = self.frame[1] >> 1
            if register == 1:
                value = 0x1080
            elif register == 10 and self.bk_tuning:
                self.bk_polls += 1
                value = 0x4000 if self.bk_polls >= 2 else 0
            elif register == 11:
                assert not self.radio.gate and self.bk_polls == 2
                value = self.bk_frequency // 10 - 760
            else:
                value = self.bk_registers.get(register, 0)
            self.response = value.to_bytes(2, "big")
        return True

    def finish_frame(self):
        if not self.frame or self.frame[0] != 0x80:
            super().finish_frame()
            return
        if self.frame[1] & 1:
            assert len(self.frame) == 2
            return
        assert len(self.frame) == 4
        register = self.frame[1] >> 1
        word = int.from_bytes(self.frame[2:4], "big")
        self.bk_registers[register] = word
        self.trace.append(("bk", bytes(self.frame[1:]).hex()))
        if register == 2:
            self.bk_powered = word != 0x0241
            if not self.bk_powered:
                self.bk_tuned = self.bk_tuning = False
        if register == 3:
            if word & 0x8000:
                assert self.bk_powered and not self.radio.gate
                self.bk_frequency = 7600 + (word & 0x03ff) * 10
                self.bk_tuned, self.bk_tuning, self.bk_polls = False, True, 0
            elif self.bk_tuning:
                assert self.bk_polls == 2
                self.bk_tuned, self.bk_tuning = True, False


class Panel(Radio, Ft8):
    tuner_model = BothTuners

    def __init__(self, elf, snapshot):
        super().__init__(elf, snapshot, group=snapshot[0x12000], open_radio=False)
        self.nor[0x13020] = snapshot[0x13020]
        self.contact = None
        self.row_levels = {GPIOA: 1 << 14, GPIOB: (1 << 3) | (1 << 4), ROWS[0][0]: 1 << 8}
        for port in self.row_levels:
            self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.drive_rows, begin=port + SET, end=port + CLEAR)
        for port in (GPIOA, GPIOB):
            self.cpu.hook_add(UC_HOOK_MEM_READ, self.read_columns, begin=port + IDR, end=port + IDR)
        self.ignore("AUDIO_PlayBeep")
        self.write32(SPI1_SR, 3)  # LCD's SPI transmit-ready and receive-ready flags.
        self.defaults()
        for side in range(2):
            self.call("RADIO_ConfigureChannel", side, 2)
        self.call("RADIO_SelectVfos")
        self.call("RADIO_SetupRegisters", 1)
        self.main_bookmarks = self.settings()[:12]
        self.main_side = self.settings()[13]
        self.pending_samples = self.audio_bank = 0

    def ignore(self, name, result=0):
        if name != "KEYBOARD_Poll":
            super().ignore(name, result)

    def drive_rows(self, _cpu, _event, address, _size, value, _context):
        port = address & ~0x3ff
        if address == port + SET:
            self.row_levels[port] = (self.row_levels[port] | (value & 0xffff)) & ~(value >> 16)
        elif address == port + CLEAR:
            self.row_levels[port] &= ~value

    def read_columns(self, _cpu, _event, address, _size, _value, _context):
        port = address - IDR
        mask = 0xf080 if port == GPIOB else 1 << 8
        level = self.read32(address) | mask
        if self.contact is not None:
            row, (column_port, bit) = self.contact
            if column_port == port and (row is None or not self.row_levels[row[0]] & (1 << row[1])):
                level &= ~(1 << bit)
        self.write32(address, level)

    def gate_write(self, cpu, event, address, size, value, context):
        super().gate_write(cpu, event, address, size, value, context)
        if hasattr(self, "bus") and address == GPIOA + SET and value & AUDIO_GATE:
            assert not (self.bus.bk_tuned and self.bus.si_tuned)

    def tick(self, times=1):
        for _ in range(times):
            self.call("SysTick_Handler")
            self.call("APP_TimeSlice10ms", limit=6000000)
            self.sample_adc()
            self.advance()

    def sample_adc(self):
        if not self.call("K10_Audio_Active"):
            self.pending_samples = self.audio_bank = 0
            return
        self.pending_samples += 80  # 8 kHz for one 10 ms foreground tick.
        if self.pending_samples >= BLOCK:
            self.pending_samples -= BLOCK
            address = self.read32(CH + 12) + self.audio_bank * len(SILENCE)
            self.cpu.mem_write(address, SILENCE)
            self.write32(DMA, 4 >> self.audio_bank)
            self.audio_bank ^= 1

    def press(self, key):
        self.contact = CONTACTS[key]
        self.tick(6)
        assert self.value("gKeyReading1") == key, key
        self.contact = None
        self.tick(6)
        assert self.value("gKeyReading1") == INVALID
        assert all(self.row_levels[port] & (1 << bit) for port, bit in ROWS)

    def enter(self, side_key=False):
        if side_key:
            assert self.nor[0x13013] == 6
            self.press(SK2)
        else:
            self.press(F)
            self.press(0)
        assert self.value("gScreenToDisplay") == FM_SCREEN and self.value("gFmRadioMode")

    def playing(self, mode, frequency, *, group=None, bfo=0):
        self.finish_upload()
        assert self.gate and self.value("gEnableSpeaker"), (mode, frequency, self.bus.trace[-4:])
        if group is not None:
            assert self.value("gScreenToDisplay") == FM_SCREEN and self.call("FM_K10Group") == group
        if mode == BK_FM:
            assert self.bus.bk_tuned and not self.bus.si_tuned
            assert self.call("BK1080_K10Active") and self.bus.bk_frequency == frequency
        else:
            assert self.bus.si_tuned and not self.bus.bk_powered
            assert self.call("K10_Broadcast_Mode") == mode and self.bus.frequency == frequency
            assert self.call("K10_Broadcast_Bfo") == (bfo & 0xffffffff)

    def idle(self):
        assert self.value("gScreenToDisplay") == MAIN and not self.value("gFmRadioMode")
        assert not self.gate and not self.value("gEnableSpeaker")
        assert not self.call("K10_Broadcast_Active") and not self.call("BK1080_K10Active")
        assert not self.bus.si_tuned and not self.bus.bk_powered and self.call("K10_RX_IsTuned")
        assert self.settings()[:12] == self.main_bookmarks and self.settings()[13] == self.main_side
        assert not self.call("K10_CW_Active") and not self.call("K10_FT8_Active")
        assert not self.call("K10_Audio_Active") and not self.call("K10_TX_Active")

    def set_ptt(self, held):
        self.write32(GPIOC + IDR, 0 if held else 1 << 13)
        self.tick(6)


def band_cycles(elf, snapshot):
    app = Panel(elf, snapshot)
    app.enter(side_key=True)
    app.playing(*GROUPS[3], group=3)
    timeline = []
    saved = {}
    for _ in range(3):
        for group, (mode, frequency) in enumerate(GROUPS):
            app.press(BAND)
            app.playing(mode, frequency, group=group)
            assert app.nor[0x12000] == group
            saved.setdefault(group, bytes(app.nor))
            use_side_key = len(timeline) % 2 != 0
            app.press(SK2 if use_side_key else EXIT)
            app.idle()
            app.enter(side_key=use_side_key)
            app.playing(mode, frequency, group=group)
            timeline.append({"band": ("FM", "LW", "MW", "SW")[group], "tuner_mode": mode,
                             "frequency": frequency if group else frequency / 100, "unit": "kHz" if group else "MHz"})
    assert app.spi.addresses and app.spi.identifications
    assert app.nor[:0x12000] == snapshot[:0x12000]
    assert app.nor[0x12001:0x260000] == snapshot[0x12001:0x260000]
    assert app.nor[0x264000:] == snapshot[0x264000:]
    assert all(0x12000 <= address < 0x13000 or 0x260000 <= address < 0x264000 for address in app.spi.addresses)
    for group, saved_nor in saved.items():
        restarted = Panel(elf, saved_nor)
        restarted.enter()
        restarted.playing(*GROUPS[group], group=group)
        restarted.press(EXIT)
        restarted.idle()
    return {"band_switches": len(timeline), "exit_reenter": len(timeline), "cold_restarts": len(saved),
            "stations": timeline[:len(GROUPS)], "other_nor_bytes_preserved": True}


def menu_cycles(elf, snapshot):
    modes = ((SI_FM, 10640), (LW_AM, 198), (MW_AM, 999), (SW_AM, 6000),
             (LSB, 7100), (USB, 14200), (BK_FM, 10640))
    app = Panel(elf, snapshot)
    visits = 0
    app.press(MENU_KEY)
    assert app.value("gScreenToDisplay") == MENU
    for order in (modes, tuple(reversed(modes))):
        for mode, frequency in order:
            app.menu(mode, "广播")
            app.playing(mode, frequency)
            app.press(EXIT)
            app.idle()
            app.press(MENU_KEY)
            assert app.value("gScreenToDisplay") == MENU
            app.menu(mode, "广播")
            app.playing(mode, frequency)
            visits += 1
    app.menu(0, "广播")
    assert not app.gate and not app.call("K10_Broadcast_Active")
    app.press(EXIT)
    app.idle()
    assert bytes(app.nor) == snapshot and not app.spi.addresses
    return {"modes": len(modes), "in_menu_switch_and_exit_reenter": visits, "off": True}


def preset_changes(elf, snapshot):
    app = Panel(elf, snapshot)
    app.enter()
    app.playing(SW_AM, 11660, group=3)
    app.press(VFO_MR)
    for key in (7, 2, 1, 5, MENU_KEY):
        app.press(key)
    app.playing(SW_AM, 7215, group=3)
    app.press(EXIT)
    app.idle()
    assert app.nor[0x12700] == 0 and struct.unpack_from("<I", app.nor, 0x12708)[0] == 721500
    new = Panel(elf, bytes(app.nor))
    new.enter()
    new.playing(SW_AM, 7215, group=3)
    new.press(VFO_MR)
    new.playing(SW_AM, 11660, group=3)
    new.press(VFO_MR)
    new.playing(SW_AM, 7215, group=3)
    return {"cold_start_vfo_khz": 7215, "recalled_preset_khz": 11660}


def abort_and_resume(elf, snapshot):
    patch = snapshot[PATCH:PATCH + SIZE]
    for interrupt in (EXIT, BAND, "ptt"):
        initial = bytearray(snapshot)
        initial[0x12000], initial[0x13020] = 1, 0
        app = Panel(elf, initial)
        app.enter()
        for _ in range((SIZE + 127) // 128 + 1):
            if app.bus.uploads:
                break
            app.advance()
        assert app.bus.uploads and not app.gate
        if interrupt == "ptt":
            app.set_ptt(True)
            app.set_ptt(False)
        else:
            app.press(interrupt)
        sent = len(app.bus.uploads[0])
        assert sent < SIZE
        if interrupt == BAND:
            app.playing(MW_AM, 1125, group=2)
        else:
            app.idle()
            app.tick(6)
            assert len(app.bus.uploads[0]) == sent
            app.enter()
            app.playing(LSB, 150, group=1)
            assert app.bus.uploads[-1] == patch
    return {"interrupted_upload_with": ["EXIT", "BAND", "PTT"], "restart_at_first_packet": True}


def priority(elf, snapshot):
    for radio_only in (0, 1):
        for group, (mode, frequency) in enumerate(GROUPS):
            initial = bytearray(snapshot)
            initial[0x12000], initial[0x13020] = group, radio_only
            app = Panel(elf, initial)
            app.enter()
            app.playing(mode, frequency, group=group)
            app.event(OPEN)
            app.tick(12)
            if radio_only:
                app.playing(mode, frequency, group=group)
            else:
                assert app.gate and app.value("gScreenToDisplay") == MAIN
                assert not app.bus.si_tuned and not app.bus.bk_powered
            app.event(CLOSE)
            if not radio_only:
                remaining = app.value("gFM_RestoreCountdown_10ms")
                assert remaining in (499, 500)
                app.tick(remaining - 1)
                assert not app.gate and not app.bus.si_tuned and not app.bus.bk_powered
                app.tick()
                app.playing(mode, frequency, group=group)
            app.set_ptt(True)
            if radio_only:
                app.playing(mode, frequency, group=group)
                assert not app.call("K10_TX_Active")
                app.set_ptt(False)
                app.press(EXIT)
            else:
                app.idle()
                app.set_ptt(False)
                app.enter()
                app.playing(mode, frequency, group=group)
                app.press(EXIT)
            app.idle()
    return {"bands": len(GROUPS), "priority_settings": 2, "call_and_ptt_cases": 8,
            "two_way_restore_ticks": 500}


def decoder_cycles(elf, snapshot):
    repetitions = 0
    for demod, mode, offset, gnss in ((1, SW_AM, 0, False), (2, LSB, -120, True), (3, USB, 230, False)):
        initial = bytearray(snapshot)
        initial[0x12000] = 3
        initial[0x13027] = gnss
        initial[0x12700:0x12710] = bytes(8) + struct.pack("<IBBh", 707400, demod, 0xff, offset)
        struct.pack_into("<H", initial, 0x13032, 800)
        app = Panel(elf, initial)
        gnss_uart = app.read32(UART + 12)
        assert bool(gnss_uart & UE) == gnss
        app.enter()
        app.playing(mode, 7074, group=3, bfo=offset)
        for second in (30, 45):
            for key in (3, 4):
                app.press(F)
                app.press(key)
                in_ft8 = key == 4
                assert app.call("K10_DecodeSourceIsSi4732")
                app.finish_upload()
                assert app.call("K10_FT8_Active" if in_ft8 else "K10_CW_Active")
                assert app.call("K10_Broadcast_Mode") == (USB if in_ft8 or mode == SW_AM else mode)
                if in_ft8:
                    assert app.read32(UART + 12) & UE
                    app.feed(f"GPRMC,1235{second}.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
                assert app.call("K10_Audio_Active") and app.read32(ADC + 0x38) == 9
                app.press(EXIT)
                assert not app.call("K10_DecodeSourceIsSi4732") and not app.call("K10_Audio_Active")
                assert app.read32(UART + 12) == gnss_uart and app.read32(ADC + 0x38) == 8
                app.playing(mode, 7074, group=3, bfo=offset)
                repetitions += 1
        app.press(EXIT)
        app.idle()
        assert not app.spi.addresses and app.nor == initial
    return {"original_modes": ["AM", "LSB", "USB"], "decoder_open_and_restore": repetitions,
            "adc_released_and_original_bfo_restored": True, "gnss_owned_and_preexisting": True}


def verify(elf, snapshot, jobs):
    checks = (
        ("bands", band_cycles), ("menu", menu_cycles), ("preset", preset_changes),
        ("loading_interruptions", abort_and_resume), ("priorities", priority), ("decoders", decoder_cycles),
    )
    results = {}
    with ProcessPoolExecutor(max_workers=min(jobs, len(checks))) as pool:
        pending = {name: pool.submit(check, elf, snapshot) for name, check in checks}
        for name, test in pending.items():
            results[name] = test.result()
            print(f"{name}: {json.dumps(results[name])}", flush=True)
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--nor", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    results = verify(args.elf, args.nor.read_bytes(), args.jobs)
    if args.report:
        args.report.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
