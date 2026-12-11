#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Drive physical BAND contacts through the resident keypad and SPI2 NOR driver."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE

from replay_resident_broadcast import Broadcast, finish_patch
from replay_resident_rx import CLEAR, GPIOA, GPIOF, IDR, SET

GPIOB = GPIOA + 0x400
SPI2_DR, SPI2_SR = 0x4000380c, 0x40003808
CHIP_SELECT = 1 << 3
BOYA = bytes.fromhex("68 40 16")
ROWS = ((GPIOF, 8), (GPIOB, 4), (GPIOB, 3), (GPIOA, 14))
CONTACTS = {
    0: (3, GPIOB, 13), 3: (2, GPIOB, 14), 13: (3, GPIOB, 15),
    10: (0, GPIOB, 15), 15: (3, GPIOB, 12), 21: (1, GPIOA, 8), 22: (3, GPIOA, 8),
}


class NorSpi:
    def __init__(self, radio, jedec=BOYA, protected=False):
        self.radio = radio
        self.jedec = jedec
        self.protected = protected
        self.frame = None
        self.result = 0xff
        self.enabled = False
        self.busy = False
        self.identifications = 0
        self.addresses = []
        cpu = radio.cpu
        cpu.mem_write(SPI2_SR, struct.pack("<I", 3))  # TXE and RXNE.
        cpu.hook_add(UC_HOOK_MEM_WRITE, self.select, begin=GPIOA + SET, end=GPIOA + CLEAR)
        cpu.hook_add(UC_HOOK_MEM_WRITE, self.exchange, begin=SPI2_DR, end=SPI2_DR)
        cpu.hook_add(UC_HOOK_MEM_READ, self.read, begin=SPI2_DR, end=SPI2_DR)

    def select(self, _cpu, _event, address, _size, value, _context):
        if address == GPIOA + CLEAR and value & CHIP_SELECT:
            assert self.frame is None
            self.frame = bytearray()
        elif address == GPIOA + SET and value & CHIP_SELECT and self.frame is not None:
            packet, self.frame = self.frame, None
            command = packet[0]
            if command == 0x06:
                assert not self.busy
                self.enabled = not self.protected
            elif command in (0x02, 0x20, 0xd8):
                assert self.enabled
                self.enabled = False
                self.busy = True
                offset = int.from_bytes(packet[1:4], "big")
                self.addresses.append(offset)
                nor = self.radio.nor
                if command in (0x20, 0xd8):
                    length = 0x1000 if command == 0x20 else 0x10000
                    assert offset % length == 0 and offset + length <= len(nor)
                    nor[offset:offset + length] = b"\xff" * length
                else:
                    data = packet[4:]
                    assert 0 < len(data) <= 256 - offset % 256
                    assert all(old & new == new for old, new in zip(nor[offset:offset + len(data)], data))
                    nor[offset:offset + len(data)] = data
            elif command == 0x9f:
                self.identifications += 1
            else:
                assert command == 0x05, packet.hex()

    def exchange(self, _cpu, _event, _address, _size, value, _context):
        assert self.frame is not None
        self.frame.append(value & 255)
        command, index = self.frame[0], len(self.frame) - 2
        self.result = 0xff
        if command == 0x9f and 0 <= index < 3:
            self.result = self.jedec[index]
        if command == 0x05 and index >= 0:
            self.result = self.busy | (self.enabled << 1)
            self.busy = False

    def read(self, cpu, _event, _address, _size, _value, _context):
        cpu.mem_write(SPI2_DR, struct.pack("<I", self.result))


class Radio(Broadcast):
    def ignore(self, name, result=0):
        if name != "KEYBOARD_Poll":
            super().ignore(name, result)

    def __init__(self, elf, snapshot, jedec=BOYA, protected=False):
        super().__init__(elf, snapshot)
        self.nor[:] = snapshot
        self.nor[0x12000] = 0
        self.nor[0x13020] = 1
        self.contact = None
        self.rows = dict.fromkeys((GPIOA, GPIOB, GPIOF), 0)
        for base in self.rows:
            self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.row, begin=base + SET, end=base + CLEAR)
        for base in (GPIOA, GPIOB):
            self.cpu.hook_add(UC_HOOK_MEM_READ, self.column, begin=base + IDR, end=base + IDR)
        self.spi = NorSpi(self, jedec, protected)
        self.ignore("AUDIO_PlayBeep")
        self.call("BOARD_GPIO_Init")
        self.call("PY25Q16_Init")
        self.defaults()
        self.call("RADIO_ConfigureChannel", 1, 2)
        self.select(0)
        self.set_value("gScreenToDisplay", 0)

    def row(self, _cpu, _event, address, _size, value, _context):
        base = address & ~0x3ff
        offset = address - base
        if offset == SET:
            self.rows[base] = (self.rows[base] | (value & 0xffff)) & ~(value >> 16)
        elif offset == CLEAR:
            self.rows[base] &= ~value

    def column(self, _cpu, _event, address, _size, _value, _context):
        base = address - IDR
        level = 0xf080 if base == GPIOB else 1 << 8
        if self.contact:
            row, port, bit = self.contact
            row_port, row_bit = ROWS[row]
            if base == port and not self.rows[row_port] & (1 << row_bit):
                assert self.read32(row_port) >> (2 * row_bit) & 3 == 1
                assert self.read32(port) >> (2 * bit) & 3 == 0
                assert self.read32(port + 0xc) >> (2 * bit) & 3 == 1
                level &= ~(1 << bit)
        self.write32(address, level)

    def press(self, key, hold_ticks=6):
        for contact, ticks in ((CONTACTS[key], hold_ticks), (None, 6)):
            self.contact = contact
            for _ in range(ticks):
                self.call("SysTick_Handler")
                self.call("APP_TimeSlice10ms", limit=6000000)
                self.call("APP_Update")
            assert all(self.rows[port] & (1 << bit) for port, bit in ROWS)
            assert self.value("gKeyReading1") == (key if contact else 19)

    def open_radio(self):
        self.press(15)  # Physical #.
        self.press(0)
        assert self.value("gScreenToDisplay") == 3 and self.gate
        assert not self.call("FM_K10Group")


def verify(elf, snapshot, expect_old_rejection):
    app = Radio(elf, snapshot)
    app.open_radio()
    previous = bytes(app.nor[:0x260000])
    if expect_old_rejection:
        app.press(22)
        assert not app.call("FM_K10Group") and not app.spi.addresses and app.spi.identifications and app.gate
        print("Old firmware reproduced: BAND debounced, JEDEC 68 40 16 read, no switch and no NOR writes")
        return

    for group in (1, 2, 3, 0):
        app.press(22, hold_ticks=75 if group == 1 else 6)  # BAND contact, PA14 / PA8.
        if group:
            finish_patch(app)
            assert app.broadcast_frequency and app.call("K10_Broadcast_Active")
        else:
            assert app.bk_frequency and not app.call("K10_Broadcast_Active")
        assert app.call("FM_K10Group") == app.nor[0x12000] == group and app.gate
    assert app.spi.identifications
    assert bytes(app.nor[:0x260000]) == previous
    assert any(0x12000 <= address < 0x13000 for address in app.spi.addresses)
    assert all(0x12000 <= address < 0x13000 or 0x260000 <= address < 0x264000
               for address in app.spi.addresses)

    for jedec, protected in ((bytes.fromhex("ef 40 15"), False), (BOYA, True)):
        app = Radio(elf, snapshot, jedec, protected)
        app.open_radio()
        for group in (1, 2, 3, 0):
            app.press(22)
            if group:
                finish_patch(app)
            assert app.call("FM_K10Group") == group and app.gate
            assert "波段未保存" in app.visible_text("UI_DisplayFM")
        assert app.nor[0x12000] == 0 and not app.spi.addresses

    app = Radio(elf, snapshot)
    app.open_radio()
    app.connected = False
    app.press(22)
    assert app.gate and app.call("FM_K10Group") == app.nor[0x12000] == 0
    assert "收音芯片未响应" in app.visible_text("UI_DisplayFM")
    assert not app.spi.addresses

    app.connected = True
    app.bk_refuse_shutdown = True
    app.press(22)
    assert app.gate and app.call("FM_K10Group") == app.nor[0x12000] == 0
    assert "收音切换失败" in app.visible_text("UI_DisplayFM")

    print("Resident BAND: physical #, 0, BAND and debounce, JEDEC 68 40 16, real SPI2 writes, four bands, "
          "unknown/protected NOR playback, absent Si4732, and BK1080 shutdown failure passed")


def verify_shortcuts(elf, snapshot):
    app = Radio(elf, snapshot)
    assert not {"广播", "广播频", "边带调", "选电台", "存电台"}.intersection(app.menu_names())
    app.nor[0x12000] = 3
    app.nor[0x12310:0x12318] = struct.pack("<IBBh", 27000, 1, 0, 0)
    app.press(0)
    assert app.value("gScreenToDisplay") == 3 and app.call("FM_K10Group") == 0 and app.gate
    assert app.nor[0x12000] == 3  # Direct FM leaves the stock last-band field intact.
    app.press(22)
    finish_patch(app)
    assert app.call("FM_K10Group") == 1 and app.gate
    for key in (3, 0, 0, 10):
        app.press(key)
    assert app.call("K10_Broadcast_Frequency") == 300 and app.gate
    app.press(21)
    assert app.call("K10_Broadcast_Frequency") == 270
    app.press(21)
    assert app.call("K10_Broadcast_Frequency") == 300
    app.press(13)
    assert app.value("gScreenToDisplay") == 0 and not app.value("gFmRadioMode")
    app.press(0, hold_ticks=75)
    assert app.value("gScreenToDisplay") == 0 and not app.value("gFmRadioMode")
    print("Resident Apps broadcast: short 0 opens FM, BAND opens LW, number 3 tunes, VFO/MR recalls and EXIT returns")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--apps-shortcuts", action="store_true")
    parser.add_argument("--nor", type=Path, required=True)
    parser.add_argument("--expect-old-rejection", action="store_true")
    args = parser.parse_args()
    verify(args.elf, args.nor.read_bytes(), args.expect_old_rejection)
    if args.apps_shortcuts:
        verify_shortcuts(args.elf, args.nor.read_bytes())
