#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Decode CW and FT8 through PB1 DMA while the modeled Si4732 is selected."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0

from replay_resident_audio import ADC, DMA
from replay_resident_broadcast import Broadcast, SIZE
from replay_resident_cps import model_nor_writes
from replay_resident_cw import BLOCK, waveform
from replay_resident_ft8 import Ft8
from replay_resident_rx import CLOSE, GPIOC, IDR, OPEN

UP, DOWN, EXIT, KEY_F, PTT = 11, 12, 13, 15, 16
MAIN, RADIO = 0, 3
SW_AM, LSB, USB = 4, 5, 6


class SiRadio(Broadcast, Ft8):
    def __init__(self, elf, snapshot, *, mode=1, bfo=0, frequency=7074, two_way=True):
        super().__init__(elf, snapshot)
        self.nor[0x12000] = 3
        self.nor[0x13020] = int(not two_way)
        self.nor[0x12700:0x12710] = bytes(8) + struct.pack("<IBBh", frequency * 100, mode, 0xff, bfo)
        struct.pack_into("<H", self.nor, 0x13032, 800)
        self.writes = model_nor_writes(self)
        self.defaults()
        self.select(0)
        self.set_value("gScreenToDisplay", MAIN)
        self.call("ACTION_FM")
        self.call("GUI_SelectNextDisplay", self.value("gRequestDisplayScreen"))
        assert self.value("gScreenToDisplay") == RADIO and self.call("FM_K10Group") == 3
        self.finish_patch()
        assert self.gate and self.broadcast_frequency == frequency

    def finish_patch(self):
        for _ in range(SIZE // 8 + 130):
            if self.gate:
                return
            self.call("APP_Update")
        assert self.gate, self.packets[-4:]

    def press_key(self, value):
        self.call("ProcessKey", value, 1, 0)
        self.call("ProcessKey", value, 0, 0)

    def decode(self, tool, *, wait=True):
        self.press_key(KEY_F)
        self.press_key(tool)
        assert self.call("K10_DecodeSourceIsSi4732")
        if wait:
            self.finish_patch()

    def labels(self):
        self.ignore("ST7565_BlitFullScreen")
        text = []

        def capture(cpu, *_):
            pointer = cpu.reg_read(UC_ARM_REG_R0)
            text.append(bytes(cpu.mem_read(pointer, 40)).partition(b"\0")[0].decode("gb2312"))
            self.ret(cpu, 0)

        hooks = []
        for name in ("UI_PrintStringSmallNormal", "UI_PrintString"):
            address = self.symbols[name][0] & ~1
            hooks.append(self.cpu.hook_add(UC_HOOK_CODE, capture, begin=address, end=address))
        self.call("UI_DisplayFM")
        for hook in hooks:
            self.cpu.hook_del(hook)
        return text

    def playback_restored(self, mode, frequency, bfo=0):
        assert not self.call("K10_DecodeSourceIsSi4732") and not self.call("K10_Audio_Active")
        assert self.value("gScreenToDisplay") == RADIO and self.call("FM_K10Group") == 3
        assert self.read32(ADC + 0x38) == 8
        self.finish_patch()
        assert self.call("K10_Broadcast_Mode") == mode and self.broadcast_frequency == frequency
        assert self.call("K10_Broadcast_Bfo") == (bfo & 0xffffffff)
        assert not self.writes


def cw_cases(elf, nor):
    app = SiRadio(elf, nor)
    before_rf = len(app.rf_writes)
    app.decode(3, wait=False)
    assert app.call("K10_CW_Active") and not app.call("K10_Audio_Active")
    assert not app.gate
    app.finish_patch()
    assert app.call("K10_Audio_Active") and app.read32(ADC + 0x38) == 9
    assert app.broadcast_frequency == 7074 and app.call("K10_Broadcast_Mode") == USB
    assert app.packets[-1] == b"\x12\0\x01\0" + struct.pack(">h", -800)
    assert not any(reg in (0x38, 0x39) for reg, _ in app.rf_writes[before_rf:])
    for _ in range(4):
        app.audio([2048] * BLOCK)
    assert app.call("K10_Audio_Peak") == 0 and not app.text()
    labels = app.labels()
    assert {"CW", "电平 0", "返回EXIT", "7074 kHz", "BFO -800 Hz"} <= set(labels)
    pcm = waveform(20, 800)
    for index in range(0, len(pcm) - BLOCK + 1, BLOCK):
        app.audio(pcm[index:index + BLOCK])
    assert app.text() == b"CQ SOS1?" and app.call("K10_Audio_Peak") > 0
    assert "CQ SOS1?" in app.labels()
    app.press_key(EXIT)
    app.playback_restored(SW_AM, 7074)

    app = SiRadio(elf, nor, mode=2, bfo=-630)
    before = len(app.packets)
    app.decode(3)
    assert app.call("K10_Broadcast_Mode") == LSB and len(app.packets) == before
    app.press_key(UP)
    assert app.call("K10_Broadcast_Bfo") == (-620 & 0xffffffff)
    app.write32(DMA, 6)
    app.call("APP_Update")
    assert not app.call("K10_CW_Active")
    app.playback_restored(LSB, 7074, -630)

    app = SiRadio(elf, nor)
    app.decode(3, wait=False)
    app.press_key(EXIT)
    app.playback_restored(SW_AM, 7074)
    assert not any(packet[0] in (0x15, 0x16) for packet in app.packets)

    app = SiRadio(elf, nor)
    app.nor[0xa0000] ^= 1
    app.decode(3, wait=False)
    app.finish_patch()
    app.playback_restored(SW_AM, 7074)
    assert "补丁校验失败" in app.labels()
    assert not any(packet[0] in (0x15, 0x16) for packet in app.packets)
    print("Si4732 CW: AM/USB, LSB/BFO preservation, CQ SOS1?, signal level, EXIT, DMA overrun and bad patch recovery passed")


def ft8_case(elf, nor, pcm):
    app = SiRadio(elf, nor, mode=2, bfo=-120)
    before = len(app.packets)
    before_rf = len(app.rf_writes)
    app.decode(4)
    assert app.call("K10_FT8_Active") and app.call("K10_GNSS_Enabled")
    assert app.call("K10_Broadcast_Mode") == USB and app.status() == "等待授时"
    assert not any(packet[0] in (0x15, 0x16) for packet in app.packets[before:])
    assert app.call("K10_FT8_Bin") == 192
    app.press_key(UP)
    assert app.call("K10_FT8_Bin") == 196 and {"FT8", "7074 kHz", "音频窗 1225 Hz"} <= set(app.labels())
    app.press_key(DOWN)
    assert app.call("K10_FT8_Bin") == 192
    app.press_key(UP)
    app.feed("GPRMC,123529.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert not app.call("K10_Audio_Active")
    app.feed("GPRMC,123530.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.call("K10_Audio_Active") and app.read32(ADC + 0x38) == 9
    app.press_key(UP)
    assert app.call("K10_FT8_Bin") == 196
    for block in struct.iter_unpack("<96h", pcm):
        app.audio([max(0, min(4095, 2048 + (sample >> 4))) for sample in block])
    assert app.status() == "译码成功" and not app.call("K10_Audio_Active")
    assert "GJ0KYZ RK9AX MO05" in app.labels()
    assert not any(reg in (0x38, 0x39) for reg, _ in app.rf_writes[before_rf:])
    app.press_key(EXIT)
    app.playback_restored(LSB, 7074, -120)
    assert not app.call("K10_GNSS_Enabled")

    app = SiRadio(elf, nor)
    app.decode(4, wait=False)
    app.feed("GPRMC,123530.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert not app.call("K10_Audio_Active")
    for _ in range(25):
        app.call("SysTick_Handler")
    app.finish_patch()
    assert app.call("K10_Audio_Active"), app.status()
    app.press_key(EXIT)
    app.playback_restored(SW_AM, 7074)

    app = SiRadio(elf, nor)
    app.decode(4, wait=False)
    app.feed("GPRMC,123530.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert not app.call("K10_Audio_Active")
    for _ in range(70):
        app.call("SysTick_Handler")
    app.finish_patch()
    assert not app.call("K10_Audio_Active")
    app.feed("GPRMC,123545.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.call("K10_Audio_Active")
    app.press_key(EXIT)
    app.playback_restored(SW_AM, 7074)
    print("Si4732 FT8: GJ0KYZ RK9AX MO05, 250 ms patch starts capture, 700 ms patch skips the slot, playback restoration passed")


def preemption(elf, nor):
    app = SiRadio(elf, nor)
    app.decode(3)
    assert app.call("K10_Audio_Active")
    app.event(OPEN)
    app.tick(12)
    assert app.gate and app.value("gScreenToDisplay") == MAIN
    assert not app.call("K10_Audio_Active") and not app.call("K10_CW_Active")
    assert not app.call("K10_DecodeSourceIsSi4732") and app.packets[-1] == b"\x11"
    app.event(CLOSE)
    app.set_value("gFM_RestoreCountdown_10ms", 1)
    app.tick()
    app.playback_restored(SW_AM, 7074)

    app = SiRadio(elf, nor, two_way=False)
    app.decode(3)
    app.write32(GPIOC + IDR, 0)
    app.call("ProcessKey", PTT, 1, 0)
    app.playback_restored(SW_AM, 7074)

    if "K10_TX_Active" in app.symbols:
        app = SiRadio(elf, nor)
        app.decode(3)
        app.tick(5)
        app.write32(GPIOC + IDR, 0)
        app.tick(12)
        assert not app.call("K10_TX_Active")
        assert not app.call("K10_Audio_Active") and not app.call("K10_DecodeSourceIsSi4732")
        assert app.value("gScreenToDisplay") == MAIN and not app.value("gFmRadioMode")
        assert app.read32(ADC + 0x38) == 8 and not app.writes
    print("Si4732 decoder preemption: ordinary call, ADC handover, station resume and PTT priority passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("nor", type=Path)
    parser.add_argument("--pcm", type=Path)
    args = parser.parse_args()
    snapshot = args.nor.read_bytes()
    cw_cases(args.elf, snapshot)
    preemption(args.elf, snapshot)
    if args.pcm:
        ft8_case(args.elf, snapshot, args.pcm.read_bytes())
