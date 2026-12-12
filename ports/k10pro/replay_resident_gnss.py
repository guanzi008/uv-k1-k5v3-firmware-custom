#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise F4HWN's GPS menu, USART1 interrupt, NMEA fix and pin ownership."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0

from replay_resident_rx import GPIOA, Receiver, fixture

UART = 0x40013800
RCC_APB2 = 0x40021040
USART1_ENABLE = 1 << 14
UE = 1 << 13
TC = 1 << 6
RXNE = 1 << 5
PIN_MODES = (0, 4, 8, 12, 0x24)
CMD = b"$PCAS03,1,1,1,0,1,1,1,1*03\r\n"
FIX = 0x20003800


class GPS(Receiver):
    def __init__(self, elf):
        super().__init__(elf, fixture())
        self.cpu.mem_map(0x40000000, 0x30000)
        self.cpu.mem_map(0xe000e000, 0x1000)
        self.set_value("SystemCoreClock", 48000000)
        self.wire = bytearray()
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.tx, begin=UART + 4, end=UART + 4)
        for offset, value in zip(PIN_MODES, (0x0146008a, 0x200, 0x112200, 0x280000, 0x7570), strict=True):
            self.write32(GPIOA + offset, value)
        self.before = self.gpio()

    def read32(self, address):
        return struct.unpack("<I", self.cpu.mem_read(address, 4))[0]

    def write32(self, address, value):
        self.cpu.mem_write(address, struct.pack("<I", value))

    def gpio(self):
        return [self.read32(GPIOA + offset) for offset in PIN_MODES]

    def tx(self, cpu, _access, _address, _size, value, _context):
        self.wire.append(value & 255)
        self.write32(UART, 0)

    def menu(self, on, label="定位"):
        index = self.menu_names().index(label)
        address, _ = self.symbols["MenuListId"]
        menu_id = bytes(self.cpu.mem_read(address + index, 1))[0]
        self.call("UI_MENU_BuildView")
        self.set_value("gMenuCursor", self.call("UI_MENU_GetViewPos", menu_id))
        assert self.call("UI_MENU_GetCurrentMenuId") == menu_id
        self.set_value("gSubMenuSelection", int(on))
        self.call("MENU_AcceptSetting", limit=5000000)

    def feed(self, sentence, *, valid=True):
        checksum = 0
        for byte in sentence.encode():
            checksum ^= byte
        for byte in f"${sentence}*{checksum ^ int(not valid):02X}\r\n".encode():
            self.write32(UART + 4, byte)
            self.write32(UART, RXNE)
            self.call("USART1_IRQHandler")
        self.call("APP_Update")

    def fix(self):
        if not self.call("K10_GNSS_Fix", FIX):
            return None
        if any(name.startswith("fixed_field") for name in self.symbols):
            lat, lon, altitude, seconds, milliseconds = struct.unpack("<iiiIH", self.cpu.mem_read(FIX, 18))
            return lat / 1e7, lon / 1e7, altitude / 1e4, seconds + milliseconds / 1000
        return struct.unpack("<dddd", self.cpu.mem_read(FIX, 32))

    def visible_text(self, display="UI_DisplayMenu"):
        self.ignore("BACKLIGHT_TurnOn")
        self.ignore("ST7565_BlitFullScreen")
        text = []

        def capture(cpu, _address, _size, _context):
            pointer = cpu.reg_read(UC_ARM_REG_R0)
            text.append(bytes(cpu.mem_read(pointer, 40)).partition(b"\0")[0].decode("gb2312"))
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

        hooks = []
        for name in ("UI_PrintStringSmallNormal", "UI_PrintString"):
            offset = self.symbols[name][0] & ~1
            hooks.append(self.cpu.hook_add(UC_HOOK_CODE, capture, begin=offset, end=offset))
        self.call(display)
        for hook in hooks:
            self.cpu.hook_del(hook)
        return text


def verify(elf):
    app = GPS(elf)
    app.write32(UART + 12, UE)
    app.menu(True)
    assert not app.call("K10_GNSS_Enabled") and app.read32(UART + 12) == UE
    assert not app.read32(RCC_APB2) & USART1_ENABLE and app.gpio() == app.before
    app.write32(UART + 12, 0)
    app.write32(UART + 8, 417)
    app.menu(True)
    assert app.call("K10_GNSS_Enabled") and app.read32(UART + 8) == 5000
    assert app.registers[0x33] & 1 and app.read32(GPIOA) >> 20 & 3 == 2
    assert app.read32(GPIOA + 0x24) >> 8 & 15 == 1

    for _ in range(300):
        app.call("K10_GNSS_Tick10ms")
    app.call("APP_Update")
    assert app.read32(UART + 8) == 1250
    for _ in range(300):
        app.call("K10_GNSS_Tick10ms")
    app.call("APP_Update")
    assert app.read32(UART + 8) == 417
    gsv = "GPGSV,1,1,01,03,20,120,36"
    app.feed(gsv, valid=False)
    assert not app.read32(UART + 12) & 8 and not app.wire
    app.feed(gsv)
    assert app.read32(UART + 12) & 8 and app.read32(GPIOA + 0x24) >> 4 & 15 == 1
    for _ in range(len(CMD) + 1):
        app.write32(UART, TC)
        app.call("APP_Update")
        app.call("APP_Update")
    assert bytes(app.wire) == CMD and not app.read32(UART + 12) & 8
    tx_masks = (3 << 18, 1 << 9, 3 << 18, 3 << 18, 15 << 4)
    assert all((old ^ new) & mask == 0 for old, new, mask in zip(app.before, app.gpio(), tx_masks))
    app.feed(gsv)
    assert bytes(app.wire) == CMD and not app.read32(UART + 12) & 8

    app.feed("GPGSA,A,3,03,11,,,,,,,,,,,1.6,0.9,1.3")
    app.feed("GNGGA,123530.00,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,")
    rmc = "GNRMC,123530.00,A,4807.038,N,01131.000,E,13.99,215.75,291124,,,A"
    app.feed(rmc, valid=False)
    assert app.fix() is None
    app.feed(rmc)
    lat, lon, altitude, _ = app.fix()
    assert abs(lat - 48.1173) < 1e-6 and abs(lon - 11.516666667) < 1e-6
    assert abs(altitude - 592.3) < 0.001 and app.call("K10_GNSS_Dimension") == 3
    assert {"N 48.11730", "E 11.51667", "定位 3D", "航速 13 kt", "航向 215°"} <= set(app.visible_text())
    for _ in range(301):
        app.call("K10_GNSS_Tick10ms")
    app.call("APP_Update")
    assert app.fix() is None and "等待定位" in app.visible_text()
    app.menu(False)
    assert app.gpio() == app.before and not app.registers[0x33] & 1
    assert not app.read32(UART + 12) and not app.read32(RCC_APB2) & USART1_ENABLE

    app.menu(True)
    app.feed(gsv)
    app.write32(UART, TC)
    app.call("APP_Update")
    app.menu(False)
    assert app.gpio() == app.before and app.read32(UART + 8) == 417
    print("Resident ARM GPS: menu, UART ownership, 3 rates, 28-byte GSV config, coordinates, expiry and pin restore passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="K10Pro ELF built with ENABLE_LTO=OFF")
    verify(parser.parse_args().elf)
