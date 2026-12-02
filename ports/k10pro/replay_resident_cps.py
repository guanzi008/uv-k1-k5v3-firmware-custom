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


class USB(Resident):
    def __init__(self, elf, nor):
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
        self.call("usbd_cdc_acm_set_dtr", 0, 1)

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
                self.call("K10_CPS_PollUsb")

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
    app = USB(elf, nor)
    app.feed(frame(read(0, 64)) + frame(hello(), corrupt=True))
    assert not app.transfers
    app.feed(frame(hello()))
    assert body(app.reply())[4:9] == b"K10F4"
    app.feed(frame(read(0, 64), corrupt=True) + frame(read(0, 64, session=0)))
    assert not app.transfers

    app.feed(frame(read(0, 64)) + frame(read(0x11380, 103)))
    assert body(app.reply())[12:] == bytes(range(64))
    assert body(app.reply())[12:] == bytes(range(103))
    app.feed(frame(read(0x11380, 128)) + frame(read(0x17000, 16)) + frame(read(0x20000, 128)))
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
    assert body(app.reply(), whiten=False)[4:9] == b"K10F4"
    app.feed(frame(read(0, 64), whiten=False))
    assert body(app.reply(), whiten=False)[12:] == bytes(range(64))
    app.feed(b"\0" * 300, poll=False)
    app.call("K10_CPS_PollUsb")
    app.feed(frame(read(0, 64), whiten=False))
    assert not app.transfers
    nor[0x18000] = 0
    app.feed(frame(hello()))
    assert not app.transfers
    print("Resident ARM CPS: VID/PID, CDC fragments, ZLP, XOR/plain CRC, public reads, protection and session reset passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
