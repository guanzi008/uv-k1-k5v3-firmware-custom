#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise F4HWN memory scanning from panel keys and the linked scan service."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC

from replay_resident import (
    ATTR_BASE, BAND_GROUP_BYTES, BAND_GROUPS, BAND_POLICY, BOOKMARK_BASE, CHANNEL_COUNT,
    NOR_FIXTURE_SIZE, RECORD_SIZE, RELOAD, Resident, enabled_bands, put_record,
)

GROUPS = 0x16000
GROUP_BYTES = 128
ALL = 33
MIX = 34
HOME = 0x5a5a
KEY_STAR = 14
KEY_UP = 11
KEY_EXIT = 13
KEY_AB = 20
KEY_VFO_MR = 21


class Panel(Resident):
    def __init__(self, firmware, nor):
        super().__init__(firmware, nor)
        # Exercise channel selection and the same F4HWN entry points as the panel.
        # Capture the RX tuning boundary. Any other unmodelled MMIO access fails.
        self.tuned = []
        address = self.symbols["RADIO_SetupRegisters"][0] & ~1
        self.cpu.hook_add(UC_HOOK_CODE, self.capture_tune, begin=address, end=address)
        self.defaults()

    def capture_tune(self, cpu, _address, _size, _context):
        self.tuned.append(self.current)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def data(self, name):
        address, size = self.symbols[name]
        return bytes(self.cpu.mem_read(address, size))

    @property
    def current(self):
        return struct.unpack_from("<H", self.settings())[0]

    def start(self):
        self.call("RADIO_ConfigureChannel", 0, RELOAD)
        self.call("MAIN_ProcessKeys", KEY_STAR, 1, 1)
        assert self.data("gScanStateDir") == b"\1"
        assert struct.unpack("<H", self.data("gNextMrChannel"))[0] == self.current
        return self.current

    def digits(self, number):
        for digit in divmod(number, 10):
            self.call("MAIN_ProcessKeys", digit, 1, 0)
            self.call("MAIN_ProcessKeys", digit, 0, 0)

    def next(self, count):
        channels = []
        for _ in range(count):
            self.call("CHFRSCANNER_ContinueScanning")
            assert self.data("gScanStateDir") != b"\0"
            assert struct.unpack("<H", self.data("gNextMrChannel"))[0] == self.current
            channels.append(self.current)
        return channels


def fixture():
    nor = bytearray(b"\xff" * NOR_FIXTURE_SIZE)
    for index in (0, 3, 7, 9, 12, 18, 20, 23, 32, 998):
        put_record(nor, index * RECORD_SIZE, 43300000 + index * 100)
        nor[ATTR_BASE + index] = 5
        nor[index * RECORD_SIZE + 0x16] = 0xff
    nor[ATTR_BASE + 500] = 5  # Attribute present, erased frequency.
    nor[7 * RECORD_SIZE + 0x16] = 31
    struct.pack_into("<6H", nor, BOOKMARK_BASE, 7, 7, 1004, 1004, 7, 7)
    return nor


def put_group(nor, group, name, priority, members):
    address = GROUPS + (group - 1) * GROUP_BYTES
    nor[address:address + 10] = name.ljust(10, b"\0")
    struct.pack_into("<2H", nor, address + 16, *priority)
    struct.pack_into(f"<{len(members)}H", nor, address + 24, *members)


def verify(elf):
    nor = fixture()
    members32 = [998, 23, 1000, 500, 3, 23, 12] + [0xffff] * 40 + [20]
    put_group(nor, 32, b"XY\xd6\xd0Z", (HOME, 12), members32)
    put_group(nor, 25, b"G25", (32, 0xffff), [18, 9, 20])
    put_group(nor, 2, b"TWO", (9, 9), [9])
    initial = bytes(nor)
    panel = Panel(elf, nor)
    assert panel.data("gListName")[31 * 4:] == b"XY?\0"
    assert panel.start() == 7
    assert panel.next(11) == [12, 998, 7, 12, 23, 7, 12, 3, 7, 12, 23]
    assert 500 not in panel.tuned and 1000 not in panel.tuned
    assert (0x16f90, 104) in panel.reads
    panel.call("MAIN_ProcessKeys", KEY_UP, 1, 0)
    assert panel.data("gScanStateDir") == b"\xff" and panel.current == 7
    assert panel.next(2) == [12, 3]

    panel.digits(25)
    assert panel.next(4) == [20, 9, 18, 20]
    panel.digits(2)
    assert panel.next(3) == [9, 9, 9]  # Equal priorities and no ordinary slot still scan.
    panel.digits(33)
    assert panel.next(4) == [3, 998, 23, 20]  # MIX visits member channels by number.
    panel.digits(0)
    assert panel.next(4) == [18, 12, 9, 7]
    assert panel.next(4) == [3, 0, 998, 32]  # ALL includes unassigned, nonmember channels.
    panel.call("MAIN_ProcessKeys", KEY_EXIT, 0, 0)
    assert panel.data("gScanStateDir") == b"\0" and panel.current == 7
    assert bytes(nor) == initial

    panel.call("MAIN_ProcessKeys", 5, 1, 1)  # F4HWN channel shortcut toggles a RAM exclusion.
    for channel in range(900, 920):
        panel.call("MR_GetChannelAttributes", channel)
    assert panel.call("RADIO_CheckValidChannel", 7, 0, 0) == 1
    assert panel.call("RADIO_CheckValidChannel", 7, 1, ALL) == 0
    panel.call("MAIN_ProcessKeys", 5, 1, 1)
    assert panel.call("RADIO_CheckValidChannel", 7, 1, ALL) == 1
    assert bytes(nor) == initial

    empty = fixture()
    panel = Panel(elf, empty)
    assert panel.start() == 9  # Starts from ALL when imported group is empty.
    nor = fixture()
    put_group(nor, 32, b"END", (HOME, 7), [0xffff] * 47 + [7])
    panel = Panel(elf, nor)
    assert panel.start() == 7 and panel.next(3) == [7, 7, 7]  # Different priority slots may refer to the same channel.
    nor = fixture()
    put_group(nor, 32, b"END", (0xffff, 0xffff), [0xffff] * 47 + [998])
    panel = Panel(elf, nor)
    assert panel.start() == 998 and panel.next(1) == [998]
    print("Resident ARM scan: groups 25/32, ordered duplicates, priorities, reverse, MIX/ALL, and RAM exclusion passed")

    nor = fixture()
    put_group(nor, 32, b"RX", (998, 0xffff), [998, 23, 3])
    nor[ATTR_BASE + 998] = 2
    nor[BAND_POLICY:BAND_POLICY + 2] = b"\1\2"
    for address in (BAND_GROUPS, BAND_GROUPS + BAND_GROUP_BYTES):
        struct.pack_into("<I", nor, address, 0x5a5a9876)
        nor[address + 16:address + 23] = b"\0\0\0\0\0\1\0"
    panel = Panel(elf, nor)
    assert panel.start() == 23 and panel.next(3) == [3, 23, 3]
    assert panel.call("RADIO_CheckValidChannel", 998, 0, 0) == 0
    panel.digits(0)
    assert 998 not in panel.next(10)
    print("Resident ARM scan: a disabled band is skipped in both priority and ordinary scan positions")

    nor = fixture()
    put_group(nor, 32, b"RX", (0xffff, 0xffff), [9, 23, 3])
    struct.pack_into("<H", nor, BOOKMARK_BASE + 2, 12)
    for key, active_a in ((KEY_AB, 7), (KEY_VFO_MR, 1004)):
        panel = Panel(elf, nor)
        assert panel.start() == 9
        panel.call("MAIN_ProcessKeys", key, 1, 0)
        assert panel.data("gScanStateDir") == b"\0"
        assert struct.unpack_from("<2H", panel.settings()) == (active_a, 12)
        assert struct.unpack_from("<H", panel.settings(), 8) == (7,)
    print("Resident ARM scan: A/B and VFO/MR keys finish the scan on its original side")


def archived_scan(elf, path):
    nor = path.read_bytes()
    panel = Panel(elf, nor)
    bands = enabled_bands(nor)
    groups = members = 0
    for group in range(1, 33):
        off = GROUPS + (group - 1) * GROUP_BYTES + 24
        expected = set()
        for index in struct.unpack_from("<48H", nor, off):
            if index < CHANNEL_COUNT and (nor[ATTR_BASE + index] & 15) in bands:
                frequency, = struct.unpack_from("<I", nor, index * RECORD_SIZE)
                if 2500000 <= frequency <= 58000000:
                    expected.add(index)
        for index in range(CHANNEL_COUNT):
            assert bool(panel.call("RADIO_CheckValidChannel", index, 1, group)) == (index in expected), (group, index)
        if expected:
            groups += 1
            members += len(expected)
    print(f"Archived NOR scan lists: {groups}/32 populated groups, {members} usable memberships")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="ELF from the K10Pro preset")
    parser.add_argument("--nor", type=Path, help="Optional original NOR archive for exhaustive membership comparison")
    args = parser.parse_args()
    verify(args.elf)
    if args.nor:
        archived_scan(args.elf, args.nor)
