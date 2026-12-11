#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay the F4HWN CDC callbacks and K8 CPS frame handling."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2

from replay_resident import Resident

SESSION = 0x78563412
XOR = bytes.fromhex("166c14e62e910d402135d5401303e980")


def crc(data):
    value = 0xffff
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0x8408 if value & 1 else 0)
    return value ^ 0xffff


def xor(data):
    return bytes(byte ^ XOR[i % len(XOR)] for i, byte in enumerate(data))


def frame(body, *, whiten=True, corrupt=False):
    data = body + struct.pack("<H", crc(body) ^ corrupt)
    return b"\xab\xcd" + struct.pack("<H", len(body)) + (xor(data) if whiten else data) + b"\xdc\xba"


def body(reply, *, whiten=True, phone=False):
    assert reply[:2] == b"\xab\xcd" and reply[-2:] == b"\xdc\xba"
    length, = struct.unpack_from("<H", reply, 2)
    packet = xor(reply[4:-2]) if whiten else reply[4:-2]
    assert length + 2 == len(packet)
    expected = crc(packet[:-2]) if phone else 0xffff
    assert struct.unpack_from("<H", packet, length)[0] == expected
    return packet[:-2]


def hello(phone=False):
    return struct.pack("<HHI20x", 0x02bc, 24 if phone else 4, SESSION)


def read(address, count, *, session=SESSION):
    return struct.pack("<HHIHHI", 0x02c3, 12, address, count, 0, session)

def write(address, data, *, phone=False):
    return struct.pack("<HHIHHI", 0x02c5, 140 if phone else 12, address, len(data), int(phone), SESSION) + data.ljust(128, b"\0")


def model_nor_writes(app, *, programmed=None, jedec=0x684016):
    app.nor.extend(b"\xff" * max(0, 0x264000 - len(app.nor)))
    mutations = []

    def returned(cpu):
        cpu.reg_write(UC_ARM_REG_R0, 1)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def ready(cpu, *_):
        returned(cpu)

    def identify(cpu, *_):
        returned(cpu)
        cpu.reg_write(UC_ARM_REG_R0, jedec)

    def erase(cpu, *_):
        address = cpu.reg_read(UC_ARM_REG_R0)
        assert address % 4096 == 0 and address < len(app.nor)
        app.nor[address:address + 4096] = b"\xff" * 4096
        mutations.append(address)
        returned(cpu)

    def program(cpu, *_):
        address, pointer, size = (cpu.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
        assert size and size <= 256 - address % 256 and address + size <= len(app.nor)
        data = bytes(cpu.mem_read(pointer, size))
        old = app.nor[address:address + size]
        assert all(a & b == b for a, b in zip(old, data))
        app.nor[address:address + size] = data
        mutations.append(address)
        if programmed is not None:
            programmed(address)
        returned(cpu)

    for name, callback in (("PY25Q16_K10DetectWritableNor", ready), ("PY25Q16_K10EraseSector", erase),
                           ("PY25Q16_K10ProgramPage", program)):
        address = app.symbols[name][0] & ~1
        app.cpu.hook_add(UC_HOOK_CODE, callback, begin=address, end=address)
    if "PY25Q16_K10JedecId" in app.symbols:
        address = app.symbols["PY25Q16_K10JedecId"][0] & ~1
        app.cpu.hook_add(UC_HOOK_CODE, identify, begin=address, end=address)
    return mutations


class USB(Resident):
    def __init__(self, elf, nor, *, dtr=True):
        super().__init__(elf, nor)
        self.transfers = []
        for name in ("usbd_initialize", "usbd_ep_start_read", "usbd_ep_open", "usbd_set_address",
                     "usbd_ep_cancel_write"):
            self.hook(name, self.ret)
        self.hook("usbd_ep_start_write", self.send)
        self.call("cdc_acm_init", self.symbols["VCP_RxBuf"][0], 256, self.symbols["VCP_RxBufPointer"][0])
        descriptor, _ = self.symbols["cdc_descriptor"]
        assert bytes(self.cpu.mem_read(descriptor + 8, 4)) == b"\xb7\x36\x01\0"
        self.call("usbd_configure_done_callback")
        self.call("usbd_cdc_acm_set_dtr", 0, dtr)

    def hook(self, name, callback):
        address = self.symbols[name][0] & ~1
        self.cpu.hook_add(UC_HOOK_CODE, callback, begin=address, end=address)

    @staticmethod
    def ret(cpu, *_):
        cpu.reg_write(UC_ARM_REG_R0, 0)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def send(self, cpu, *_):
        ep, address, size = (cpu.reg_read(reg) for reg in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
        assert ep == 0x81
        self.transfers.append(bytes(cpu.mem_read(address, size)) if size else b"")
        self.ret(cpu)

    def feed(self, data, *, poll=True):
        address, _ = self.symbols["read_buffer"]
        for start in range(0, len(data), 64):
            packet = data[start:start + 64]
            self.cpu.mem_write(address, packet)
            self.call("usbd_cdc_acm_bulk_out", 2, len(packet))
            if poll:
                self.call("K10_CPS_PollUsb", limit=5000000)

    def reply(self):
        frame_data, = self.transfers
        self.transfers.clear()
        self.call("usbd_cdc_acm_bulk_in", 0x81, len(frame_data))
        if len(frame_data) == 64:
            assert self.transfers == [b""]
            self.transfers.clear()
            self.call("usbd_cdc_acm_bulk_in", 0x81, 0)
        self.call("K10_CPS_PollUsb")
        return frame_data


def verify(elf):
    nor = bytearray(b"\xff" * 0x40000)
    nor[:64] = bytes(range(64))
    nor[0x11380:0x113e7] = bytes(range(103))
    app = USB(elf, nor, dtr=False)
    app.feed(frame(read(0, 64)) + frame(hello(), corrupt=True))
    assert not app.transfers
    app.feed(frame(hello()))
    assert body(app.reply())[4:14] == b"8.01.F4HWN"
    app.feed(frame(read(0, 64), corrupt=True) + frame(read(0, 64, session=0)))
    assert not app.transfers

    app.feed(frame(read(0, 64)) + frame(read(0x11380, 103)))
    assert body(app.reply())[12:] == bytes(range(64))
    assert body(app.reply())[12:] == bytes(range(103))
    app.feed(frame(read(0, 128)) + frame(read(0x20000, 128)))
    assert body(app.reply())[12:] == nor[:128]
    assert body(app.reply())[12:] == nor[0x20000:0x20080]
    app.feed(frame(read(0x1ff000, 16)) + frame(read(0x1fefc0, 128)))
    assert not app.transfers

    app.feed(frame(hello()) + frame(read(0, 64)))
    assert len(app.transfers) == 1
    app.call("usbd_event_reset_handler")
    app.transfers.clear()
    app.call("usbd_configure_done_callback")
    app.call("usbd_cdc_acm_set_dtr", 0, 1)
    app.feed(frame(read(0, 64)))
    assert not app.transfers
    app.feed(frame(hello(), whiten=False))
    assert body(app.reply(), whiten=False)[4:14] == b"8.01.F4HWN"
    app.feed(frame(read(0, 64), whiten=False))
    assert body(app.reply(), whiten=False)[12:] == bytes(range(64))
    app.feed(b"\0" * 300, poll=False)
    app.call("K10_CPS_PollUsb")
    app.feed(frame(read(0, 64), whiten=False))
    assert not app.transfers
    nor[0x18000] = 0
    app.feed(frame(hello()))
    assert not app.transfers
    print("Resident ARM CPS: DTR-off HELLO, VID/PID, CDC fragments, ZLP, XOR/plain CRC, reads and protection passed")

    nor[0x18000] = 0xff
    mutations = model_nor_writes(app)
    app.feed(frame(hello()))
    assert body(app.reply())[4:14] == b"8.01.F4HWN"
    new = struct.pack("<I", 43507500) + bytes(60)
    app.feed(frame(write(998 * 64, new)))
    assert body(app.reply()) == struct.pack("<HHI", 0x02c6, 4, 998 * 64)
    assert nor[998 * 64:999 * 64] == new and nor[0x11000 + 998] == 0x65
    # Deleting a channel changes only its attribute; the reserved tail stays unchanged.
    end_block = bytearray(nor[0x11380:0x11400])
    end_block[102] = 0xff
    app.feed(frame(write(0x11380, end_block)))
    assert body(app.reply()) == struct.pack("<HHI", 0x02c6, 4, 0x11380)
    assert nor[998 * 64:999 * 64] == new and nor[0x11000 + 998] == 0xff
    count = len(mutations)
    app.feed(frame(write(0x20000, new)) + frame(write(999 * 64, new)))
    assert not app.transfers and count == len(mutations)
    print("Resident ARM CPS: CH999 write, acknowledge only after verified storage, protected ranges and logical deletion passed")

    before = bytes(nor[:0x260000])
    tables = (
        (0x10100, 128, 0, struct.pack("<I", 14552500)),
        (0x12100, 128, 8, struct.pack("<I", 8750000)),
        (0x13000, 128, 16, b"\x01"),
        (0x15000, 16, 0, struct.pack("<H", 1001)),
        (0x16000, 128, 0, b"GROUP"),
        (0x1a000, 128, 16, b"123"),
        (0x1a800, 128, 16, b"456"),
        (0x1e000, 128, 0x28, b"N0CALL"),
        (0x2e000, 128, 0, struct.pack("<I", 0) + b"\0" * 20 + b"TEST" + b"\0" * 100),
        (0x2e080, 128, 0, b"\0" * 128),
    )
    expected = bytearray(before)
    for address, count, offset, value in tables:
        assert offset + len(value) <= count
        expected[address + offset:address + offset + len(value)] = value
        block = bytes(expected[address:address + count])
        app.feed(frame(write(address, block)))
        assert body(app.reply()) == struct.pack("<HHI", 0x02c6, 4, address)
        app.feed(frame(read(address, count)))
        assert body(app.reply())[12:] == block
        saved = len(mutations)
        app.feed(frame(write(address, block)))
        assert body(app.reply()) == struct.pack("<HHI", 0x02c6, 4, address)
        assert len(mutations) == saved
    assert nor[:0x260000] == expected
    assert app.call("K10_CPS_TakeConfigChanges") == 15

    for address, count, offset, value in (
            (0x10100, 128, 0, struct.pack("<I", 43322500)),
            (0x12100, 128, 13, b"\0"),
            (0x13000, 128, 0x34, b"\0"),
            (0x15000, 16, 0, b"\0\xff"),
            (0x16000, 128, 20, b"\0"),
            (0x1a000, 128, 16, b"\x01"),
            (0x1e000, 128, 1, b"\0"),
            (0x2e000, 128, 4, b"\x01"),
            (0x14000, 112, 0, b"\0"),
            (0x18000, 128, 0, b"\0"),
    ):
        block = bytearray(nor[address:address + count])
        block[offset:offset + len(value)] = value
        saved = len(mutations)
        app.feed(frame(write(address, block)))
        assert not app.transfers and len(mutations) == saved
    assert nor[:0x260000] == expected
    print("Resident ARM CPS: 10 public configuration blocks, idempotent replay and reserved-field rejections passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
