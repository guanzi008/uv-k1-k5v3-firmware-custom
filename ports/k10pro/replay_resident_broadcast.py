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
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2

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
        self.si_stc = False
        self.bk_id = 0x1080
        self.bk_connected = True
        self.bk_address = False
        self.bk_read = self.bk_write = None
        self.bk_writes = []
        self.bus_events = []
        self.bk_frequency = 0
        self.bk_tuning = False
        self.bk_polls = 0
        self.bk_stc_after = 2
        self.bk_bad_readback = False
        self.bk_refuse_shutdown = False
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
            self.bus_events.append(("bk", (self.bk_write, word)))
            if self.bk_refuse_shutdown and (self.bk_write, word) == (2, 0x0241):
                self.bk_write = None
                self.ret(cpu, -1)
                return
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
        self.bus_events.append(("si", packet))
        self.last = packet[0]
        if self.last in (0x20, 0x40):
            self.broadcast_frequency = int.from_bytes(packet[2:4], "big")
            self.si_stc = False
        elif packet == b"\x14":
            self.si_stc = True
        elif packet in (b"\x22\x01", b"\x42\x01"):
            assert self.si_stc and not self.gate
            self.si_stc = False
        elif packet == b"\x11":
            self.si_stc = False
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
            response = bytes((0x80 | self.si_stc,))
        elif self.last == 0x10:
            response = b"\x80\x20" + bytes(7)
        else:
            assert self.last in (0x22, 0x42) and length == 8
            response = b"\x80\0" + struct.pack(">H", self.broadcast_frequency ^ self.bad_frequency) + bytes(4)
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
    status = app.call("K10_Broadcast_Status")
    expected = "频率回读不符".encode("gb2312") + b"\0"
    assert bytes(app.cpu.mem_read(status, len(expected))) == expected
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
        app.nor[0x13020] = 0
        app.nor[0x13030] = archive[0x13030]
        model_nor_writes(app)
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


def enter_radio(elf, nor, *, two_way, side_key=False):
    app = Broadcast(elf, nor)
    app.nor[0x12000:0x13000] = nor[0x12000:0x13000]
    app.nor[0x13020] = int(not two_way)
    app.nor[0x13030] = nor[0x13030]
    app.nor[0x13011:0x13015] = nor[0x13011:0x13015]
    app.nor_changes = model_nor_writes(app)
    app.defaults()
    app.select(0)
    app.set_value("gScreenToDisplay", 0)
    if side_key:
        assert app.nor[0x13013] == 6  # SK2 short press assigned to the broadcast receiver
        app.call("ACTION_Handle", 17, 0, 0)  # F4HWN KEY_SIDE2 released
    else:
        app.call("ACTION_FM")
    app.call("GUI_SelectNextDisplay", app.value("gRequestDisplayScreen"))
    return app


def finish_patch(app):
    for _ in range(SIZE // 8 + 130):
        if app.gate:
            return
        app.call("APP_Update")
    assert app.gate, app.packets[-4:]


def radio_key(app, key):
    app.call("FM_ProcessKeys", key, 1, 0, limit=5000000)
    app.call("FM_ProcessKeys", key, 0, 0, limit=5000000)


def verify_stock_band(elf, stock, snapshot, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from fwtool import unpack_firmware
    from replay_bk1080 import Bus
    from replay_broadcast import Original
    from replay_radio_presets import original

    class StockBands(Original):
        def __init__(self, raw, nor):
            super().__init__(raw, bytearray(nor))
            self.commands = []
            self.start(self.nor)
            self.uc.mem_map(0x50000000, 0x2000)
            self.bus = Bus(self.uc)
            # The de-noise delays and LCD clear are modeled just like the bus.
            for address, callback in ((0x08019d80, self.write_selector), (0x080190b8, self.leave),
                                      (0x08014954, self.leave)):
                self.uc.hook_add(UC_HOOK_CODE, callback, begin=address, end=address)
            self.uc.mem_write(0x2000006c, b"\x01")
            self.run(0x0800f49c, max_instructions=150000)
            self.run(0x0800e750, max_instructions=400000)

        def write_selector(self, uc, *_):
            address, source, count = (uc.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
            assert (address, count) == (0x12000, 8)
            self.nor[address:address + count] = uc.mem_read(source, count)
            self.leave(uc)

        def key(self):
            self.run(0x08008e3c, registers=((UC_ARM_REG_R0, 16), (UC_ARM_REG_R1, 1), (UC_ARM_REG_R2, 0)),
                     max_instructions=400000)
            return struct.unpack("<I", self.uc.mem_read(0x200001e4, 4))[0]

    raw = unpack_firmware(stock.read_bytes()).raw
    nor = bytearray(snapshot.read_bytes())
    before = bytes(nor[0x12000:0x13000])
    app = enter_radio(elf, nor, two_way=False, side_key=True)
    assert app.call("FM_K10Group") == nor[0x12000] == 3
    expected, _, memory = original(raw, nor)
    assert app.gate and app.broadcast_frequency == expected[0]
    assert app.call("K10_Broadcast_Preset") == (memory[1] + 1 if memory[0] else 0)
    app.event(OPEN)
    app.tick(12)
    assert app.gate and app.value("gScreenToDisplay") == 3  # DISPLAY_FM
    app.write32(0x50000810, 0)  # PTT low
    app.tick(6)
    assert app.gate and app.value("gFmRadioMode")
    if "K10_TX_Active" in app.symbols:
        assert not app.call("K10_TX_Active")
    assert bytes(app.nor[0x12000:0x13000]) == before
    print(f"Original NOR: SK2 opens the archived SW station {expected[0]} kHz, "
          "radio priority retains playback on incoming carrier and PTT")

    nor[0x12000] = 0
    reference = StockBands(raw, nor)
    app = enter_radio(elf, nor, two_way=True)
    assert app.gate and app.bk_frequency == reference.bus.frequency
    groups = []
    for group in (1, 2, 3, 0):
        word = reference.key()
        radio_key(app, 22)  # KEY_BAND
        if group:
            finish_patch(app)
        assert app.call("FM_K10Group") == app.nor[0x12000] == reference.nor[0x12000] == group
        if group:
            assert app.broadcast_frequency == word // 100
        else:
            assert app.bk_frequency == word // 1000
        groups.append(group)
        app.call("FM_ProcessKeys", 22, 1, 1)
        app.call("FM_ProcessKeys", 22, 0, 1)
        assert app.nor[0x12000] == group
    assert bytes(app.nor[0x12001:0x13000]) == bytes(nor[0x12001:0x13000])
    stopped = app.bus_events.index(("bk", (2, 0x0241)))
    first_am = next(i for i, event in enumerate(app.bus_events) if event == ("si", b"\x01\x31\x05"))
    assert stopped < first_am

    app.connected = False
    radio_key(app, 22)
    assert app.gate and app.call("FM_K10Group") == app.nor[0x12000] == 0
    app.connected = True
    app.bk_refuse_shutdown = True
    radio_key(app, 22)
    assert app.call("FM_K10Group") == app.nor[0x12000] == 0
    app.bk_refuse_shutdown = False

    # A save spanning two NOR pages uses a single verified broadcast-sector transaction.
    old = bytes(app.nor[0x12000:0x13000])
    slots, count = app.symbols["gFM_Channels"]
    assert count == 64
    app.cpu.mem_write(slots, struct.pack("<H", 973))
    app.cpu.mem_write(slots + count - 2, struct.pack("<H", 1079))
    assert app.call("FM_K10SaveSelection", limit=5000000)
    expected = bytearray(old)
    struct.pack_into("<I", expected, 0x110, 9730000)
    struct.pack_into("<I", expected, 0x208, 10790000)
    assert bytes(app.nor[0x12000:0x13000]) == bytes(expected)
    writes = len(app.nor_changes)
    assert app.call("FM_K10SaveSelection", limit=5000000) and len(app.nor_changes) == writes
    app.cpu.mem_write(slots, b"\xff" * count)
    app.set_value("gFM_ScanState", 1)
    app.set_value("gFM_AutoScan", 1)
    radio_key(app, 13)
    assert bytes(app.nor[0x12000:0x13000]) == bytes(expected)
    assert app.gate and not app.value("gFM_ScanState") and not app.value("gFM_AutoScan")
    for _ in range(3):
        radio_key(app, 22)
        finish_patch(app)
    selected = app.broadcast_frequency
    app.event(OPEN)
    app.tick(12)
    assert app.gate and app.value("gScreenToDisplay") == 0 and not app.call("K10_Broadcast_Active")
    assert app.packets[-1] == b"\x11"
    app.event(CLOSE)
    remaining = app.value("gFM_RestoreCountdown_10ms")
    assert remaining in (499, 500)
    app.tick(remaining - 1)
    assert not app.gate and not app.call("K10_Broadcast_Active")
    app.tick()
    assert app.gate and app.broadcast_frequency == selected and app.value("gScreenToDisplay") == 3

    radio_key(app, 21)  # VFO/MR
    for key in (7, 2, 1, 5, 10):  # 7215 kHz and MENU
        radio_key(app, key)
    assert app.broadcast_frequency == 7215
    radio_key(app, 13)  # EXIT
    assert not app.gate and not app.value("gFmRadioMode") and app.packets[-1] == b"\x11"
    assert bytes(app.nor[0x12700:0x12701]) == b"\0"
    assert struct.unpack_from("<I", app.nor, 0x12708)[0] == 721500
    reopened = enter_radio(elf, app.nor, two_way=True)
    assert reopened.gate and reopened.call("FM_K10Group") == 3 and reopened.broadcast_frequency == 7215
    print("Stock BAND matches LW, MW, SW, FM in order; long press, absent Si4732, failed BK1080 shutdown, "
          "muted handoff, five-second radio restore, NOR VFO reopen and atomic FM bank save passed")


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
        verify_stock_band(args.elf, args.stock, args.nor, args.research)
