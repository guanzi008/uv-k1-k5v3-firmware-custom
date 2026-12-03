#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare the F4HWN broadcast menu's Si4732 bus commands and audio ownership."""

import argparse
import hashlib
from pathlib import Path
import struct
import sys
from replay_resident_cps import model_nor_writes

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1

from replay_resident_gnss import GPS
from replay_resident_rx import CLOSE, OPEN

PATCH, SIZE = 0xa0000, 0x3dd8


class Broadcast(GPS):
    def __init__(self, elf, snapshot):
        super().__init__(elf)
        self.nor.extend(b"\xff" * (PATCH + SIZE - len(self.nor)))
        if snapshot:
            self.nor[PATCH:PATCH + SIZE] = snapshot[PATCH:PATCH + SIZE]
        self.packets = []
        self.last = 0
        self.broadcast_frequency = 0
        self.connected = True
        self.bad_frequency = False
        self.bk_id = 0x1080
        self.bk_connected = True
        self.bk_address = False
        self.bk_read = self.bk_write = None
        self.bk_writes = []
        self.bk_frequency = 0
        self.bk_tuning = False
        self.bk_polls = 0
        self.bk_stc_after = 2
        self.bk_bad_readback = False
        self.ignore("SYSTICK_DelayUs")
        for name, callback in (("I2C_Write", self.address), ("I2C_WriteBuffer", self.write_packet),
                               ("I2C_ReadBuffer", self.read_packet)):
            address = self.symbols[name][0] & ~1
            self.cpu.hook_add(UC_HOOK_CODE, callback, begin=address, end=address)
        self.ignore("I2C_Start")
        self.ignore("I2C_Stop")
        self.set_value("gScreenToDisplay", 1)  # DISPLAY_MENU

    @staticmethod
    def ret(cpu, value):
        cpu.reg_write(UC_ARM_REG_R0, value & 0xffffffff)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def address(self, cpu, *_):
        value = cpu.reg_read(UC_ARM_REG_R0)
        if self.bk_address:
            self.bk_address = False
            assert value & 1
            self.bk_read = value >> 1
            self.ret(cpu, 0 if self.bk_connected else -1)
            return
        if value == 0x80:
            assert self.registers[0x33] & 4
            self.bk_address = self.bk_connected
            self.ret(cpu, 0 if self.bk_connected else -1)
            return
        assert value in (0x22, 0x23)
        self.ret(cpu, 0 if self.connected else -1)

    def write_packet(self, cpu, *_):
        address, length = cpu.reg_read(UC_ARM_REG_R0), cpu.reg_read(UC_ARM_REG_R1)
        packet = bytes(cpu.mem_read(address, length))
        if self.bk_write is not None:
            assert length == 2
            word = int.from_bytes(packet, "big")
            self.bk_writes.append((self.bk_write, word))
            if self.bk_write == 3 and word & 0x8000:
                self.bk_frequency = 10 * (760 + (word & 0x7fff))
                self.bk_tuning = True
                self.bk_polls = 0
            elif self.bk_write == 3:
                self.bk_tuning = False
            self.bk_write = None
            self.ret(cpu, 0)
            return
        if packet[0] == 0x80:
            assert length == 2 and not packet[1] & 1
            self.bk_write = packet[1] >> 1 if self.bk_connected else None
            self.ret(cpu, 0 if self.bk_connected else -1)
            return
        self.packets.append(packet)
        self.last = packet[0]
        if self.last in (0x20, 0x40):
            self.broadcast_frequency = int.from_bytes(packet[2:4], "big")
        self.ret(cpu, 0)

    def read_packet(self, cpu, *_):
        address, length = cpu.reg_read(UC_ARM_REG_R0), cpu.reg_read(UC_ARM_REG_R1)
        if self.bk_read is not None:
            assert length == 2
            if self.bk_read == 1:
                value = self.bk_id
            elif self.bk_read == 10:
                assert not self.gate and self.bk_tuning
                self.bk_polls += 1
                value = 0x4000 if self.bk_polls >= self.bk_stc_after else 0
            elif self.bk_read == 11:
                assert not self.gate and self.bk_polls >= self.bk_stc_after
                value = (self.bk_frequency // 10 - 760) ^ self.bk_bad_readback
            else:
                raise AssertionError(self.bk_read)
            self.bk_read = None
            response = struct.pack(">H", value)
        elif length == 1:
            response = b"\x81"
        elif self.last == 0x10:
            response = b"\x80\x20" + bytes(7)
        else:
            assert self.last in (0x22, 0x42) and length == 8
            response = b"\x81\0" + struct.pack(">H", self.broadcast_frequency ^ self.bad_frequency) + bytes(4)
        assert len(response) == length
        cpu.mem_write(address, response)
        self.ret(cpu, length)


def verify(elf, snapshot):
    app = Broadcast(elf, snapshot)
    base = app.frequency
    mutations = model_nor_writes(app)
    app.menu(1, "广播")
    assert app.gate and app.broadcast_frequency == 8750 and app.call("K10_Broadcast_Active")
    app.menu(9780, "广播频")
    assert app.broadcast_frequency == 9780
    for mode, hz in ((2, 198), (3, 999), (4, 6000)):
        app.menu(mode, "广播")
        assert app.broadcast_frequency == hz and app.gate
    for mode, group, maximum, stored, edited in (
        (1, 0, 32, 9750, 9790), (2, 1, 32, 243, 250),
        (3, 2, 32, 1206, 1215), (4, 3, 128, 7455, 7465),
    ):
        app.menu(mode, "广播")
        assert app.call("K10_Broadcast_Presets") == maximum
        address = 0x12108 + 512 * group + 8 * maximum
        scale = 100 if group else 1000
        app.nor[address:address + 8] = struct.pack("<IBBh", stored * scale, bool(group), 0xa5, 0)
        app.menu(maximum, "选电台")
        assert app.broadcast_frequency == stored and app.call("K10_Broadcast_Preset") == maximum
        app.menu(edited, "广播频")
        app.menu(maximum, "存电台")
        assert struct.unpack("<IBBh", app.nor[address:address + 8]) == (edited * scale, bool(group), 0xa5, 0)
        written = len(mutations)
        app.menu(maximum, "存电台")
        assert len(mutations) == written
        app.menu(1, "选电台")
        assert app.broadcast_frequency == edited and "预置为空" in app.visible_text()
    app.bad_frequency = True
    app.menu(6300, "广播频")
    assert not app.gate and app.frequency == base and not app.call("K10_Broadcast_Active")
    app.bad_frequency = False

    before = len(app.packets)
    app.menu(5, "广播")
    assert not app.gate
    if snapshot:
        for _ in range(SIZE // 8 + 130):
            app.call("APP_Update")
        assert app.gate and app.broadcast_frequency == 7100
        patch = b"".join(packet for packet in app.packets[before:] if packet[0] in (0x15, 0x16))
        assert patch == snapshot[PATCH:PATCH + SIZE]
        app.menu(-530, "边带调")
        assert app.packets[-1] == b"\x12\0\1\0" + struct.pack(">h", -530)
        address = 0x12710
        app.nor[address:address + 8] = struct.pack("<IBBh", 845000, 2, 0xa5, -650)
        app.menu(1, "选电台")
        assert app.gate and app.broadcast_frequency == 8450 and app.call("K10_Broadcast_Bfo") == 0xfffffd76
        app.menu(6, "广播")
        assert app.gate and app.broadcast_frequency == 14200
        assert len([packet for packet in app.packets if packet[0] in (0x15, 0x16)]) == SIZE // 8
        app.set_value("gScreenToDisplay", 0)
        app.call("APP_Update")
        assert not app.gate and app.frequency == base and not app.call("K10_Broadcast_Active")
        print("Resident ARM Si4732: 1979 original patch packets, LSB/USB, BFO and main receiver restore passed")
    else:
        for _ in range(130):
            app.call("APP_Update")
        assert not app.gate and not app.call("K10_Broadcast_Active")
        assert not any(packet[0] in (0x15, 0x16) for packet in app.packets[before:])

    print("Resident ARM Si4732: FM/LW/MW/SW preset read and save, tuning readback and fault mute passed")

    app = Broadcast(elf, None)
    app.select(1)
    assert app.frequency == 43507500 and not app.registers[0x33] & 4
    app.bk_id = 0x1234
    app.menu(7, "广播")
    assert not app.gate and not app.bk_writes and not app.registers[0x33] & 4
    app.bk_id = 0x1080
    app.menu(7, "广播")
    assert app.gate and app.bk_frequency == 8750 and app.registers[0x33] & 4
    assert [reg for reg, _ in app.bk_writes[:34]] == list(range(34))
    assert app.bk_writes[2] == (2, 0x2201)
    assert app.bk_writes[34:] == [(25, 0xa83c), (25, 0xa8bc), (5, 0x0a5f), (3, 115), (3, 0x8073), (3, 115)]
    app.menu(9787, "广播频")
    assert app.bk_frequency == app.call("K10_Broadcast_Frequency") == 9780
    app.menu(0, "广播")
    assert app.bk_writes[-1] == (2, 0x0241)
    assert not app.gate and app.frequency == 43507500 and not app.registers[0x33] & 4
    previous = len(app.bk_writes)
    app.menu(7, "广播")
    assert app.bk_writes[previous:] == [(2, 0x2201), (5, 0x0a5f), (3, 115), (3, 0x8073), (3, 115)]
    app.menu(1, "广播")
    assert app.bk_writes[-1] == (2, 0x0241) and app.gate and app.broadcast_frequency == 8750
    app.menu(7, "广播")
    app.bk_connected = False
    app.menu(9000, "广播频")
    assert not app.gate and not app.call("K10_Broadcast_Active")
    assert app.frequency == 43507500 and not app.registers[0x33] & 4
    for fault in ("timeout", "readback"):
        app = Broadcast(elf, None)
        if fault == "timeout":
            app.bk_stc_after = 100
        else:
            app.bk_bad_readback = True
        app.menu(7, "广播")
        assert not app.gate and not app.call("K10_Broadcast_Active")
        assert app.bk_writes[-1] == (2, 0x0241) and app.frequency == 14552500
        if fault == "timeout":
            assert app.bk_polls == 16
    print("Resident ARM BK1080: STC/READCHAN, mono, 100 kHz grid, muted retune, timeout and fault recovery passed")


def verify_bk_pins(elf, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from replay_bk1080 import Bus, PORT, SDA

    class PortBus(Bus):
        def input(self, uc, kind, address, size, value, context):
            lines = self.lines
            # F4HWN releases SDA by changing MODER to input. The output
            # latch can still hold the previous ACK while the slave drives.
            mode, = struct.unpack("<I", uc.mem_read(PORT, 4))
            if (mode >> 18) & 3 == 0:
                self.lines |= SDA
            super().input(uc, kind, address, size, value, context)
            self.lines = lines

    app = GPS(elf)
    app.ignore("SYSTICK_DelayUs")
    app.set_value("gScreenToDisplay", 1)
    app.select(1)
    app.write32(PORT, (1 << 16) | (1 << 18))
    bus = PortBus(app.cpu)
    # The shared pin model covers the probe and writes. The command-level
    # replay above drives the tune-complete and read-channel status bytes.
    def tune_status(cpu, *_):
        register = cpu.reg_read(UC_ARM_REG_R0)
        if register in (10, 11):
            assert not app.gate and bus.frequency
            value = 0x4000 if register == 10 else bus.frequency // 10 - 760
            cpu.mem_write(cpu.reg_read(UC_ARM_REG_R1), struct.pack("<H", value))
            Broadcast.ret(cpu, 1)

    read = app.symbols["BK1080_ReadRegisterRaw"][0] & ~1
    app.cpu.hook_add(UC_HOOK_CODE, tune_status, begin=read, end=read)
    app.menu(7, "广播")
    assert bus.packets[0] == (0x80, 3) and bus.read_ack[:2] == [True, False]
    assert len(bus.writes()) == 40 and bus.frequency == 8750
    assert app.gate and app.registers[0x33] & 4
    app.menu(9787, "广播频")
    assert bus.writes()[-3:] == [(3, 218), (3, 0x80da), (3, 218)] and bus.frequency == 9780
    app.menu(0, "广播")
    assert bus.writes()[-1] == (2, 0x0241)
    assert not app.gate and not app.registers[0x33] & 4
    bus.present = False
    app.menu(7, "广播")
    assert not app.gate and app.frequency == 43507500
    print("Resident BK1080 PB8/PB9: GPIO transactions, read ACK/NACK, tune and absent-chip recovery passed")


def compare_stock_fm(elf, stock, snapshot, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from replay_bk1080 import Stock
    from replay_startup_channels import STOCK_HASH
    from fwtool import unpack_firmware

    raw = unpack_firmware(stock.read_bytes()).raw
    assert hashlib.sha256(raw).hexdigest() == STOCK_HASH
    archive = bytearray(snapshot.read_bytes())
    frequencies = []
    for mode, index, value in ((None, None, None), (0, 0, 9785971), (1, 31, 10800000)):
        if mode is not None:
            archive[0x12100:0x12102] = bytes((mode, index))
            struct.pack_into("<I", archive, 0x12108 + (0 if mode == 0 else 8 * (index + 1)), value)
        reference = Stock(raw, archive)
        reference.open()
        assert reference.gate
        expected = reference.bus.writes()
        assert expected[2] == (2, 0x0201)
        assert [word for reg, word in reference.writes if reg == 0x47][-1] == 0x6042
        expected[2] = (2, 0x2201)
        expected.append((3, expected[-1][1] & 0x03ff))

        app = Broadcast(elf, None)
        app.nor[0x12100:0x12210] = archive[0x12100:0x12210]
        app.defaults()
        app.select(0)
        app.set_value("gScreenToDisplay", 0)
        app.call("ACTION_FM")
        app.call("GUI_SelectNextDisplay", app.value("gRequestDisplayScreen"))
        assert app.gate and app.registers[0x47] == 0x6042
        assert app.bk_writes == expected and app.bk_frequency == reference.bus.frequency
        frequencies.append(app.bk_frequency)

        app.event(OPEN)
        app.tick(12)
        assert app.gate and app.registers[0x47] == 0x6142 and not app.call("BK1080_K10Active")
        assert app.bk_writes[-1] == (2, 0x0241)
        app.event(CLOSE)
        app.set_value("gFM_RestoreCountdown_10ms", 1)
        app.tick()
        assert app.gate and app.registers[0x47] == 0x6042 and app.bk_frequency == reference.bus.frequency
        app.call("FM_TurnOff")
        assert not app.gate and app.registers[0x47] == 0x6142

        app.set_value("gScreenToDisplay", 1)
        app.menu(7, "广播")
        assert app.gate and app.bk_frequency == reference.bus.frequency
        assert app.call("K10_Broadcast_Preset") == (14 if mode is None else 0 if mode == 0 else 32)

    assert frequencies == [10640, 9780, 10800], frequencies
    print("Stock CHI 8.01.49 and F4HWN: 3 FM start frequencies, tuner commands, and BK4829 audio mute matched")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--nor", type=Path)
    parser.add_argument("--research", type=Path)
    parser.add_argument("--stock", type=Path)
    args = parser.parse_args()
    verify(args.elf, args.nor.read_bytes() if args.nor else None)
    if args.research:
        verify_bk_pins(args.elf, args.research)
    if args.stock and args.nor and args.research:
        compare_stock_fm(args.elf, args.stock, args.nor, args.research)
