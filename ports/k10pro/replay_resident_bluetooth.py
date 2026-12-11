#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Drive the F4HWN BT menu and the stock USART3/DMA6 data path."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys
from zipfile import ZipFile

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident_band_gpio import NorSpi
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
        self.call("APP_Update", limit=15000000)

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
    app.menu(True, "蓝牙")
    assert not app.call("K10_Bluetooth_State") and app.read32(CHANNEL) == 1
    app.write32(CHANNEL, 0)
    app.write32(CHANNEL + 4, 7)
    app.write32(REMAP, 0x1903)
    app.menu(True, "蓝牙")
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
    app.packets(frame(hello(phone=True), whiten=False))
    assert app.take(64)[4:12] == b"8.01.49\0"
    assert app.call("K10_Bluetooth_State") == 3
    send(0x0323, b"\1")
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
    assert app.take(64)[4:12] == b"8.01.49\0"
    send(0x0323, b"\0")
    assert app.call("K10_Bluetooth_State") == 2
    app.menu(False, "蓝牙")
    assert not app.call("K10_Bluetooth_State") and not app.registers[0x33] & 2
    assert app.read32(CHANNEL + 4) == 7 and app.read32(REMAP) == 0x1903
    assert before == tuple(app.read32(GPIO + offset) for offset in pins)
    print("Resident ARM Bluetooth: AF4, USART3 115200, DMA6 wrap/fault, module handshake, CPS read/write and restore passed")


def compare_android(elf, stock_path, nor_path, research, apk):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_bluetooth import Factory, check_android

    raw = unpack_firmware(stock_path.read_bytes()).raw
    assert hashlib.sha256(raw).hexdigest() == STOCK_HASH
    snapshot = nor_path.read_bytes()
    app = Bluetooth(elf)
    app.nor[:] = snapshot
    stock = Factory(raw, bytearray(snapshot))
    mutations = NorSpi(app).addresses
    app.call("PY25Q16_Init")
    app.menu(True, "蓝牙")

    def exchange(message):
        packet = frame(message, whiten=False)
        reference = stock.send(packet)
        assert reference, message[:16].hex()
        for i in range(0, len(packet), 20):
            app.packets(packet[i:i + 20])
        observed = app.take(len(reference))
        return observed, body(reference, whiten=False, phone=True)

    module = struct.pack("<HH", 0x0320, 24) + b"PHY6235SC".ljust(24, b"\0")
    actual, reference = exchange(module)
    assert actual == reference and actual[4:20] == snapshot[0x13118:0x13128]
    for command, state in ((0x0322, b""), (0x0323, b"\1\0\0\0")):
        packet = frame(struct.pack("<HH", command, len(state)) + state, whiten=False)
        assert not stock.send(packet)
        app.packets(packet)
    actual, reference = exchange(hello(phone=True))
    assert len(actual) == len(reference) == 56 and actual[:4] == reference[:4]
    assert actual[20:24] == reference[20:24] == bytes(4)
    assert actual[4:20].split(b"\0", 1)[0] == reference[4:20].split(b"\0", 1)[0]

    attrs = snapshot[0x11000:0x11000 + 999]
    channels = [i for i, attr in enumerate(attrs) if (attr & 15) < 7]
    assert channels
    cases = [(slot * 64, 64) for slot in channels]
    cases += [(0x11000 + offset, min(128, 999 - offset)) for offset in range(0, 999, 128)]
    cases += [(0x10000 + 64 * i, 64) for i in range(14)]
    cases += [(0x16000 + 128 * i, 128) for i in range(32)]
    cases += [(0x13010, 1), (0x1302d, 1), (0x13078, 8), (0x14060, 16), (0x17000, 4),
              (0x1a000, 24), (0x1a800, 24), (0x12108, 128), (0x1e007, 1),
              (0x1e028, 8), (0x1e038, 56), (0x1e070, 56), (0x1e0a8, 4), (0x1e0c8, 56)]
    if apk:
        native = check_android(apk)
        with ZipFile(apk) as package:
            schema = json.loads(package.read("assets/flutter_assets/assets/K8.json"))["table"]
        for name in ("startup_settings", "keyboard_settings", "noaa", "gen_freq", "general_settings",
                     "channel_settings", "radio_settings", "basic_settings", "simulated_settings",
                     "simulated_frequency_settings", "tone", "dtmf", "FM_settings", "LW_settings",
                     "MW_settings", "SW_settings"):
            for field in schema[name]["fields"]:
                address = int(field["addr"], 16) + field["offset"]
                length = field["length"]
                if 0x14000 <= address < 0x15000 and address != 0x14060:
                    continue  # Protected signaling credentials stay out of the public table.
                cases.extend((address + offset, min(128, length - offset))
                             for offset in range(0, length, 128))
        print(f"Official Android 1.1.0-68 K8 table and {native['native_crc_cases']} native CRC cases verified")

    cases += [(0x15000 + offset, 2) for offset in range(0, 16, 2)]
    cases += [(0x2e000, 4), (0x2e018, 56)]
    cases += [(0x19000 + offset, 1) for offset in (1, 2, 3, 8, 9, 10)]
    for group in range(8):
        start = 0x1c000 + group * 272
        cases += [(start, 4), (start + 8, 8), (start + 16, 128), (start + 144, 16)]
    picture = 0x45000
    picture_chunks = [(offset, min(128, 1032 - offset)) for offset in range(0, 1032, 128)]
    cases += [(picture + offset, count) for offset, count in picture_chunks]

    for addr, count in dict.fromkeys(cases):
        actual, reference = exchange(read(addr, count))
        assert actual == reference and actual[12:] == snapshot[addr:addr + count], (hex(addr), count)
    assert not mutations and bytes(app.nor) == snapshot

    slot = channels[0]
    record = snapshot[slot * 64:(slot + 1) * 64]
    free = attrs.index(0xff)
    changes = ((free * 64, record), (0x11000 + free, bytes([attrs[slot] & 15])),
               (0x13010, bytes([1 if not snapshot[0x13010] else 0])),
               (0x1e007, bytes([snapshot[0x1e007] ^ 4])), (0x1e0a8, record[:4]),
               (0x14060, b"K10 fixture\0".ljust(16, b"\0")),
               (0x1500c, struct.pack("<H", 1007)), (0x1301e, struct.pack("<H", 23)),
               (0x2e000, struct.pack("<I", 0)), (0x2e018, b"PRESET".ljust(56, b" ")))
    for addr, data in changes:
        actual, reference = exchange(write(addr, data, phone=True))
        assert actual == reference == struct.pack("<HHI", 0x02c6, 4, addr)
        actual, reference = exchange(read(addr, len(data)))
        assert actual == reference and actual[12:] == data

    old_picture = bytes(app.nor[picture:picture + 1032])
    image = struct.pack("<IHH", 0x9abc5a5a, 1024, 0) + bytes(range(256)) * 4
    app.packets(frame(write(picture + 128, image[128:256], phone=True), whiten=False))
    assert not app.value("sent")
    for offset, count in picture_chunks:
        address = picture + offset
        actual, reference = exchange(write(address, image[offset:offset + count], phone=True))
        assert actual == reference == struct.pack("<HHI", 0x02c6, 4, address)
        if offset < 1024:
            assert app.nor[picture:picture + 1032] == old_picture
    assert app.nor[picture:picture + 1032] == image
    for offset, count in picture_chunks:
        actual, reference = exchange(read(picture + offset, count))
        assert actual == reference and actual[12:] == image[offset:offset + count]
    assert app.nor[picture + 1032:picture + 4096] == snapshot[picture + 1032:picture + 4096]
    exchange(write(0x13017, b"\x03", phone=True))
    for name in ("ST7565_BlitStatusLine", "ST7565_BlitFullScreen", "ST7565_ContrastAndInv"):
        app.ignore(name)
    app.call("UI_DisplayWelcome")
    status, size = app.symbols["gStatusLine"]
    frame_buffer, frame_size = app.symbols["gFrameBuffer"]
    assert bytes(app.cpu.mem_read(status, size)) == image[8:8 + size]
    assert bytes(app.cpu.mem_read(frame_buffer, frame_size)) == image[8 + size:]

    # Isolated regression fixture for a stock attribute with upper bits set.
    # The supplied NOR is unmodified and contains no example of that case.
    address = 0x11000 + free
    app.nor[address] |= 0xa0
    before = len(mutations)
    app.packets(frame(write(address, bytes([attrs[slot] & 15]), phone=True), whiten=False))
    assert app.take(16) == struct.pack("<HHI", 0x02c6, 4, address)
    assert app.nor[address] == (attrs[slot] & 15) | 0xa0 and len(mutations) == before
    assert nor_path.read_bytes() == snapshot
    print(f"Stock Android K8 stream: {len(set(cases))} exact NOR reads, {len(changes) + len(picture_chunks)} write/readback pairs, "
          "atomic boot picture, and attribute preservation passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--stock", type=Path)
    parser.add_argument("--nor", type=Path)
    parser.add_argument("--research", type=Path)
    parser.add_argument("--apk", type=Path)
    args = parser.parse_args()
    verify(args.elf)
    if args.stock and args.nor and args.research:
        compare_android(args.elf, args.stock, args.nor, args.research, args.apk)
