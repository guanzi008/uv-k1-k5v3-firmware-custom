#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Drive the F4HWN BT menu and the stock USART3/DMA6 data path."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident_cps import body, frame, hello, model_nor_writes, read, write
from replay_resident_gnss import GPS, TC

UART, GPIO, DMA = 0x40004800, 0x50000400, 0x40020000
AHB = 0x40021038
REMAP = 0x4001000c
CHANNEL = DMA + 0x6c
WRAP, ERROR, FLAGS = 1 << 21, 1 << 23, 15 << 20


class Bluetooth(GPS):
    def __init__(self, elf):
        super().__init__(elf)
        self.bt_wire = bytearray()
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.bt_tx, begin=UART + 4, end=UART + 4)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.ack_dma, begin=DMA + 4, end=DMA + 4)

    def bt_tx(self, _cpu, _access, _address, _size, value, _context):
        self.bt_wire.append(value & 255)
        self.write32(UART, 0)

    def ack_dma(self, _cpu, _access, _address, _size, value, _context):
        if value & (1 << 20):
            self.write32(DMA, self.read32(DMA) & ~FLAGS)

    def packets(self, data):
        remaining = self.read32(CHANNEL + 4)
        address = self.read32(CHANNEL + 12)
        for byte in data:
            self.cpu.mem_write(address + 200 - remaining, bytes([byte]))
            remaining -= 1
            if remaining == 0:
                remaining = 200
                self.write32(DMA, self.read32(DMA) | WRAP)
        self.write32(CHANNEL + 4, remaining)
        self.call("APP_Update", limit=5000000)

    def take(self, count):
        self.bt_wire.clear()
        for _ in range(count):
            self.write32(UART, TC)
            self.call("APP_Update")
            self.call("APP_Update")
        assert len(self.bt_wire) == count
        return body(self.bt_wire, whiten=False, phone=True)


def verify(elf):
    app = Bluetooth(elf)
    app.nor[0x13118:0x13128] = b"K10 Fixture\0\0\0\0\0"
    app.nor[0x10000:0x10040] = bytes(range(64))
    pins = (0, 4, 8, 12, 0x24)
    before = (0x55446677, 0x1200, 0x300000, 0x200000, 0x765400)
    for offset, value in zip(pins, before):
        app.write32(GPIO + offset, value)
    app.write32(AHB, 1)
    app.write32(CHANNEL, 1)
    app.menu(True, b"BT")
    assert not app.call("K10_Bluetooth_State") and app.read32(CHANNEL) == 1
    app.write32(CHANNEL, 0)
    app.write32(CHANNEL + 4, 7)
    app.write32(REMAP, 0x1903)
    app.menu(True, b"BT")
    assert app.call("K10_Bluetooth_State") == 1 and app.registers[0x33] & 2
    assert app.read32(UART + 8) == 417 and app.read32(GPIO + 0x24) >> 8 & 255 == 0x44
    assert app.read32(CHANNEL) == 0xa1 and app.read32(REMAP) == 0x0b03

    def send(command, payload=b""):
        app.packets(frame(struct.pack("<HH", command, len(payload)) + payload, whiten=False))

    send(0x0320, b"Fixture Module\0\0" + bytes(8))
    assert app.take(32)[4:] == b"K10 Fixture\0\0\0\0\0" + bytes(4)
    assert "Fixture Module" in app.visible_text()
    send(0x0322)
    assert app.call("K10_Bluetooth_State") == 2
    send(0x0323, b"\1")
    app.packets(frame(hello(phone=True), whiten=False))
    assert app.take(64)[4:9] == b"K10F4"
    model_nor_writes(app)
    new = struct.pack("<I", 43322500) + bytes(60)
    app.packets(frame(write(998 * 64, new, phone=True), whiten=False))
    assert app.take(16) == struct.pack("<HHI", 0x02c6, 4, 998 * 64)
    app.packets(frame(read(998 * 64, 64), whiten=False))
    assert app.take(84)[12:] == new
    app.packets(frame(write(0x13010, b"\1", phone=True), whiten=False))
    assert app.take(16) == struct.pack("<HHI", 0x02c6, 4, 0x13010)
    app.packets(frame(read(0x13010, 1), whiten=False))
    assert app.take(21)[12:] == b"\1" and app.nor[0x13010] == 1
    app.packets(frame(write(0x13034, b"\0", phone=True), whiten=False))
    app.write32(UART, TC)
    app.call("APP_Update")
    assert not app.value("sent") and app.nor[0x13034] == 0xff
    for _ in range(9):
        app.packets(frame(read(0x10000, 64), whiten=False))
        assert app.take(84)[12:] == bytes(range(64))

    app.write32(DMA, ERROR)
    app.call("APP_Update")
    app.bt_wire.clear()
    app.packets(frame(read(0x10000, 64), whiten=False))
    app.write32(UART, TC)
    app.call("APP_Update")
    assert not app.bt_wire
    app.packets(frame(hello(phone=True), whiten=False))
    assert app.take(64)[4:9] == b"K10F4"
    send(0x0323, b"\0")
    assert app.call("K10_Bluetooth_State") == 2
    app.menu(False, b"BT")
    assert not app.call("K10_Bluetooth_State") and not app.registers[0x33] & 2
    assert app.read32(CHANNEL + 4) == 7 and app.read32(REMAP) == 0x1903
    assert before == tuple(app.read32(GPIO + offset) for offset in pins)
    print("Resident ARM Bluetooth: AF4, USART3 115200, DMA6 wrap/fault, module handshake, CPS read/write and restore passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
