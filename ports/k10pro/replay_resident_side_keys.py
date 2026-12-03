#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare stock side-key selections and drive the resident accessory actions."""

import argparse
from hashlib import sha256
from pathlib import Path
import struct
import sys

from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2

from replay_resident_bluetooth import AHB, CHANNEL, GPIO, UART, Bluetooth
from replay_resident_cps import model_nor_writes
from replay_resident_gnss import UART as GNSS_UART

SK1, SK2, SK3 = 18, 17, 23
GENERAL = 0x13000
GPS, BT = 0x27, 0x1c
SLOTS = (0x11, 0x12, 0x13, 0x14, 0x2e, 0x2f)
MAPPING = (0x200023f9, 0x200023fa, 0x200023fb, 0x200023fc, 0x20002416, 0x20002417)
NATIVE_TO_ACTION = (0, 2, 3, 4, 5, 29, 6, 7, 23, 27, 25, 26, 28)
PHASES = ((1, 0), (0, 0), (1, 1), (0, 1))


class Panel(Bluetooth):
    def __init__(self, elf, snapshot):
        super().__init__(elf)
        self.nor[:] = snapshot
        self.writes = model_nor_writes(self)
        self.ignore("AUDIO_PlayBeep")
        self.defaults()
        for side in range(2):
            self.call("RADIO_ConfigureChannel", side, 2)
        self.call("RADIO_SelectVfos")
        self.call("RADIO_SetupRegisters", 1)
        self.set_value("gScreenToDisplay", 0)

    def key_event(self, key, pressed, held):
        self.call("ProcessKey", key, pressed, held, limit=5000000)

    def key_hold(self, key):
        self.key_event(key, 1, 0)
        self.key_event(key, 1, 1)
        self.key_event(key, 0, 1)


def compare_mappings(elf, raw, fixture, original):
    count = 0
    for shift in (*range(15), 255):
        nor = fixture()
        for index, offset in enumerate(SLOTS):
            nor[GENERAL + offset] = 255 if shift == 255 else (index + shift) % 15
        stock = original(raw)
        stock.start(nor)
        app = Panel(elf, nor)
        observed = []
        for key, stock_key, slot in ((SK1, 24, 0), (SK2, 23, 2), (SK3, 25, 4)):
            for held in (False, True):
                code = stock.uc.mem_read(MAPPING[slot + held], 1)[0]
                assert app.call("ACTION_SideFunction", key, held) == NATIVE_TO_ACTION[code]
                observed.append(code)
            for pressed, held in PHASES:
                stock.run(0x0800c678, 0x0800c758, ((UC_ARM_REG_R0, stock_key), (UC_ARM_REG_R1, pressed),
                                                   (UC_ARM_REG_R2, held)))
                action = NATIVE_TO_ACTION[stock.uc.reg_read(UC_ARM_REG_R0)]
                assert action == (app.call("ACTION_SideFunction", key, held) if pressed == held else 0)
                count += 1
        if shift == 255:
            assert observed == [2, 10, 6, 11, 8, 5]
    return count


def verify_accessories(elf, archive):
    nor = bytearray(archive)
    nor[GENERAL + GPS] = nor[GENERAL + BT] = 1
    nor[GENERAL + 0x12], nor[GENERAL + 0x14] = 10, 11
    app = Panel(elf, nor)
    for key, offset, mask, function, uart in (
        (SK1, GPS, 1, "K10_GNSS_Enabled", GNSS_UART),
        (SK2, BT, 2, "K10_Bluetooth_State", UART),
    ):
        before = bytearray(app.nor[GENERAL:GENERAL + 4096])
        assert app.call(function) and app.registers[0x33] & mask
        app.key_event(key, 1, 0)
        assert app.nor[GENERAL:GENERAL + 4096] == before
        app.key_event(key, 1, 1)
        assert not app.call(function) and not app.registers[0x33] & mask
        before[offset] = 0
        assert app.nor[GENERAL:GENERAL + 4096] == before
        app.key_event(key, 0, 1)
        assert app.nor[GENERAL:GENERAL + 4096] == before
        app.key_hold(key)
        before[offset] = 1
        assert app.nor[GENERAL:GENERAL + 4096] == before
        assert app.call(function) and app.registers[0x33] & mask and app.read32(uart + 0xc) & (1 << 13)

    app.feed("GPRMC,123519.00,A,4807.038,N,01131.000,E,0,0,291124,,,A")
    assert app.fix() is not None
    assert (app.read32(GPIO + 0x24) >> 8) & 0xff == 0x44 and app.read32(CHANNEL) & 1
    if "gWakeUp" in app.symbols:
        app.ignore("ST7565_FixInterfGlitch")
        app.set_value("gWakeUp", 1)
        app.call("APP_TimeSlice500ms")
        assert app.call("K10_Bluetooth_State") and app.registers[0x33] & 2
    app.key_hold(SK2)
    app.write32(AHB, 1)
    app.write32(CHANNEL, 1)
    app.key_hold(SK2)
    assert not app.call("K10_Bluetooth_State") and app.nor[GENERAL + BT] == 0
    assert app.read32(CHANNEL) == 1
    restored = Panel(elf, app.nor)
    assert restored.call("K10_GNSS_Enabled") and not restored.call("K10_Bluetooth_State")

    nor[GENERAL + GPS] = nor[GENERAL + BT] = 0
    app = Panel(elf, nor)
    app.ignore("K10_MEMORY_WriteConfig", 0)
    app.key_hold(SK1)
    app.key_hold(SK2)
    assert not app.call("K10_GNSS_Enabled") and not app.call("K10_Bluetooth_State")
    assert not app.registers[0x33] & 3 and not app.writes


def verify_clock(elf, raw, fixture):
    from replay_rx_tones import Original

    rtc, backup, power = 0x40002800, 0x4002105c, 0x40007000
    text = 0x20003800
    comparisons = 0
    for zone in (0, 1, 23, 39, 47, 48, 65535):
        nor = fixture()
        nor[GENERAL + 0x11] = 12
        struct.pack_into("<H", nor, GENERAL + 0x1e, zone)
        stock = Original(raw, nor)
        app = Panel(elf, nor)
        app.write32(backup, 0x8103)
        app.key_event(SK1, 0, 0)
        for seconds in (0, 3599, 86399, 86400, 0x0123ffff, 0x01240000, 0x4a3b08af, 0xffffffff):
            for address, word in ((rtc + 0x18, seconds >> 16), (rtc + 0x1c, seconds & 0xffff)):
                stock.uc.mem_write(address, struct.pack("<I", word))
                app.write32(address, word)
            stock.run(0x0801a124)
            stock.run(0x0801a068, 0x0801a096,
                      ((UC_ARM_REG_R0, stock.uc.reg_read(UC_ARM_REG_R0)), (UC_ARM_REG_R1, 0x20001400)))
            h, m, s = stock.uc.mem_read(0x20001404, 3)
            assert app.call("K10_ClockText", text)
            assert bytes(app.cpu.mem_read(text, 9)) == f"{h:02}:{m:02}:{s:02}".encode() + b"\0"
            comparisons += 1
        app.key_event(SK1, 0, 0)
        assert not app.call("K10_ClockText", text)

    app = Panel(elf, nor)
    app.key_event(SK1, 0, 0)
    assert app.call("K10_ClockText", text) and bytes(app.cpu.mem_read(text, 9)) == b"--:--:--\0"
    app.write32(backup, 3)  # LSE ready.
    app.call("K10_ClockText", text)
    app.write32(rtc + 4, 0x28)  # Synchronized, configuration permitted.
    app.call("K10_ClockText", text)
    assert app.read32(rtc + 0xc) == 32767 and not app.read32(power) & 0x100
    print(f"Stock RTC: {comparisons} timezone/counter cases, cold start and backup protection passed")


def verify(elf, stock, nor, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_startup_channels import StockStartup, fixture

    raw = unpack_firmware(stock.read_bytes()).raw
    assert sha256(raw).hexdigest() == STOCK_HASH
    count = compare_mappings(elf, raw, fixture, StockStartup)
    verify_accessories(elf, nor.read_bytes())
    verify_clock(elf, raw, fixture)
    print(f"Stock side keys: {count} selection and event-phase comparisons passed")
    print("Resident side keys: GNSS USART1, BLE USART3/DMA, stock NOR reload, occupied DMA and failed-write rollback passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--stock", type=Path, required=True)
    parser.add_argument("--nor", type=Path, required=True)
    parser.add_argument("--research", type=Path, required=True)
    args = parser.parse_args()
    verify(args.elf, args.stock, args.nor, args.research)
