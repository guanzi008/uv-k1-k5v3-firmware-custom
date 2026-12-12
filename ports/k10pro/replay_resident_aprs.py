#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise the resident APRS receiver through the ADC and the panel."""

import argparse
import hashlib
import math
from pathlib import Path
import random
import struct
import sys

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident_bluetooth import Bluetooth
from replay_resident_cps import USB, body as cps_body, frame as cps_frame, hello, model_nor_writes, read
from replay_resident_cw import BLOCK, Decoder
from replay_resident_gnss import GPS
from replay_resident_rx import CLOSE, GPIOC, IDR, OPEN
from replay_resident_tx import Transceiver, tx_fixture

TIM16 = 0x40014400
NVIC = 0xe000e100
REPORTS, INBOX, OUTBOX = 0x22000, 0x26000, 0x2a000


def fcs(payload):
    crc = 0xffff
    for byte in payload:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x8408 if crc & 1 else 0)
    return (crc ^ 0xffff).to_bytes(2, "little")


def address(call, ssid, last=False):
    return bytes(c << 1 for c in call.ljust(6).encode()) + bytes((0x60 | (ssid << 1) | int(last),))


def frame(info):
    payload = address("APRS", 0) + address("N0CALL", 7) + address("WIDE1", 1, True) + b"\3\xf0" + info
    return payload + fcs(payload)


def tone_words(payload):
    flag = [(0x7e >> bit) & 1 for bit in range(8)]
    bits = flag * 45
    ones = 0
    remaining = len(payload) * 8
    for byte in payload:
        for bit in range(8):
            one = (byte >> bit) & 1
            bits.append(one)
            ones = ones + 1 if one else 0
            remaining -= 1
            if ones == 5 and remaining:
                bits.append(0)
                ones = 0
    bits.extend(flag * 5)
    space = False
    words = []
    for bit in bits:
        if not bit:
            space = not space
        words.append(22714 if space else 12389)
    return words


def afsk(payload, baud=1200, noise=0):
    words = tone_words(payload)
    phase = 0.12
    rng = random.Random(1024)
    audio = [2000] * 25
    for sample in range(math.ceil(len(words) * 8000 / baud)):
        hz = 1200 if words[int(sample * baud / 8000)] == 12389 else 2200
        phase += 2 * math.pi * hz / 8000
        audio.append(round(2000 + 700 * math.sin(phase) + rng.uniform(-noise, noise)))
    audio.extend([2000] * (2 * BLOCK))
    return audio


def feed(app, audio):
    for offset in range(0, len(audio) - BLOCK + 1, BLOCK):
        app.audio(audio[offset:offset + BLOCK])


def read_packet(app, pointer=None):
    if pointer is None:
        pointer = app.call("K10_APRS_LastPacket")
    if not pointer:
        return None
    data = bytes(app.cpu.mem_read(pointer, 93))
    return data[:10].split(b"\0", 1)[0], data[10:91].split(b"\0", 1)[0], data[91]


def verify_rx(elf):
    for baud, noise in ((1200, 0), (1194, 28), (1206, 50)):
        app = Decoder(elf)
        model_nor_writes(app)
        has_history = "aprs_history_read" in app.symbols
        app.menu(0 if has_history else 1, "收报文")
        if has_history:
            app.call("MENU_ProcessKeys", 10, 1, 0)
            app.call("MENU_ProcessKeys", 10, 0, 0)
            assert app.value("gIsInSubMenu") and app.call("K10_APRS_Monitor")
        app.call("APP_Update")
        assert app.call("K10_APRS_Capturing")
        assert app.frequency == 14552500 and app.read32(0x40012438) == 9
        payload = frame(b">APRS TEST")
        feed(app, afsk(payload[:-1] + bytes((payload[-1] ^ 0x80,)), baud, noise))
        assert read_packet(app) is None
        feed(app, afsk(payload, baud, noise))
        assert read_packet(app) == (b"N0CALL-7", b">APRS TEST", 7)
        assert "N0CALL-7" in app.visible_text()
        if has_history:
            app.call("MENU_ProcessKeys", 13, 1, 0)
            app.call("APP_Update")
        else:
            app.menu(0, "收报文")
        assert not app.call("K10_APRS_Monitor")
        app.restored()

    app = Decoder(elf)
    model_nor_writes(app)
    app.nor[0x1e007] = 1
    original = bytes(app.nor[:0x200000])
    app.menu(1, "后台包")
    if has_history:
        assert app.nor[0x3d] == 1
        assert bytes(app.nor[:0x200000]) == original[:0x3d] + b"\1" + original[0x3e:]
        app.call("RADIO_ConfigureChannel", 0, 2)
    app.set_value("gScreenToDisplay", 0)
    app.event(OPEN)
    assert app.call("K10_APRS_Capturing")
    feed(app, afsk(frame(b">FILTERED")))
    assert read_packet(app) is None
    body = b"!3145.99N/10955.23E>Test"
    feed(app, afsk(frame(body)))
    assert read_packet(app) == (b"N0CALL-7", body, 0)
    app.event(CLOSE)
    app.restored()

    app.event(OPEN)
    assert app.call("K10_APRS_Capturing")
    app.write32(GPIOC + IDR, 0)
    app.call("APP_Update")
    assert not app.call("K10_Audio_Active")
    app.write32(GPIOC + IDR, 1 << 13)
    app.event(CLOSE)
    app.restored()
    print("Resident APRS RX: three audio rates, noise, CRC, type filter, panel and carrier/PTT recovery passed")
    if has_history:
        # VFO B, 136 MHz band. The opposite side and calibration stay untouched.
        vfo, flag = 0x10140, 0x1017d
        app.nor[vfo:vfo + 64] = app.nor[:64]
        app.nor[0x11000 + 1001] = 2
        before = bytes(app.nor[:0x200000])
        assert app.call("K10_CHANNEL_SaveAprsRx", 1001, 1, 0, limit=5_000_000)
        assert bytes(app.nor[:0x200000]) == before[:flag] + b"\0" + before[flag + 1:]
        assert app.call("K10_CHANNEL_SaveAprsRx", 1001, 1, 1, limit=5_000_000)
        assert bytes(app.nor[:0x200000]) == before
    if "K10_Bluetooth_ReportAprs" in app.symbols:
        verify_bluetooth_rx(elf)


def verify_stock_rx(elf, stock_path, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_aprs import sample_nor
    from replay_aprs_history import OriginalHistory, framed

    raw = unpack_firmware(stock_path.read_bytes()).raw
    assert hashlib.sha256(raw).hexdigest() == STOCK_HASH
    header = bytes.fromhex("82a0a88aa6a866848ea88aa6a87903f0")
    prefixes = (b"!", b"=", b"/", b"@", b"'", b"`", b";", b")", b"!!", b"#", b"*", b"_",
                b"$W", b"$G", b"$B", b">", b"?", b"T", b"~")
    messages = (b":AA1ABC-12:hello", b":AA1ABC-12:hello{1234", b":AA1ABC-12:ack1",
                b":AA1ABC-12:rej4", b":AA1ABC-12:ACK4", b":UNKNOWN  :hello", b":ALL      :hello")
    fixtures = tuple(prefix + b"4512.00N/12015.00E>" for prefix in prefixes) + messages
    count = 0
    for mask in (255, 0, 0x55, 0xaa):
        for info in fixtures:
            packet = framed(header + info)
            stock = OriginalHistory(raw, sample_nor(b""))
            stock.uc.mem_write(0x200029b8 + 23, bytes([mask]))
            stock.uc.mem_write(0x40002818, struct.pack("<II", 0x6b04, 0x3063))
            stock.receive(packet)

            app = Decoder(elf)
            model_nor_writes(app)
            app.nor[0x1e007], app.nor[0x1e00e] = mask, 12
            app.nor[0x1e028:0x1e02e] = b"AA1ABC"
            app.write32(0x4002105c, 0x8103)
            app.write32(0x40002818, 0x6b04)
            app.write32(0x4000281c, 0x3063)
            app.menu(1, "后台包")
            app.set_value("gScreenToDisplay", 0)
            app.event(OPEN)
            assert app.call("K10_APRS_Capturing")
            feed(app, afsk(packet))
            app.event(CLOSE)
            app.call("APP_Update", limit=5_000_000)

            end = 24 + len(packet) - 2
            candidate = [(slot, bytes(app.nor[slot:slot + end])) for slot in (REPORTS, INBOX, OUTBOX)
                         if app.nor[slot] != 255]
            expected = [(slot, page[:end]) for slot, page in stock.pages]
            assert candidate == expected, (mask, info)
            count += 1
    print(f"Stock 8.01.49 APRS RX: {count} filter and history cases matched slot, time, sender, kind and RF payload")


def verify_bluetooth_rx(elf):
    class BluetoothDecoder(Bluetooth, Decoder):
        pass

    app = BluetoothDecoder(elf)
    model_nor_writes(app)
    app.nor[0x1e007] = 0  # Stock still reports these packets to a linked phone.
    app.menu(1, "蓝牙")
    app.packets(cps_frame(hello(phone=True), whiten=False))
    assert app.take(64)[4:12] == b"8.01.49\0"
    app.bt_wire.clear()
    app.menu(1, "收报文")
    app.set_value("gIsInSubMenu", 1)
    app.call("APP_Update")
    assert app.call("K10_APRS_Capturing")
    packet = frame(b">FILTERED ON RADIO")
    request = cps_frame(read(0, 4), whiten=False)
    app.packets(request[:7])
    feed(app, afsk(packet))
    assert not app.bt_wire and read_packet(app) is None
    app.packets(request[7:])
    assert app.take(24)[12:] == app.nor[:4]
    assert app.take(144) == struct.pack("<HHH2x", 0x02e1, 132, len(packet) - 2) + packet[:-2].ljust(128, b"\0")
    # An RF frame with bad FCS must never become a live report either.
    feed(app, afsk(packet[:-1] + bytes((packet[-1] ^ 1,))))
    app.bt_wire.clear()
    app.write32(0x40004800, 1 << 6)
    app.call("APP_Update")
    app.call("APP_Update")
    assert not app.bt_wire
    print("Resident APRS RX Bluetooth: stock 0x02E1, RF FCS, local filtering and CPS response priority passed")


def history_page(sequence, payload, station=b"N0CALL-7", kind=7, timestamp=0):
    assert len(payload) <= 233
    header = struct.pack("<II12sB3s", sequence, timestamp, station, kind, b"\xff" * 3)
    return header + payload[:-2].ljust(232, b"\0")


def read_history(app, ring, age=0):
    pointer = 0x20003900
    return read_packet(app, pointer) if app.call("aprs_history_read", ring, age, pointer) else None


def verify_history(elf):
    class HistoryDecoder(Decoder):
        def call(self, name, *args, limit=500000):
            # Journal overwrites perform several full-sector CRC passes.
            if name == "APP_Update":
                limit = max(limit, 5000000)
            return super().call(name, *args, limit=limit)

    app = HistoryDecoder(elf)
    mutations = model_nor_writes(app)
    app.nor[0x1e028:0x1e02e] = b"K1XYZ\0"
    app.nor[0x1e00e] = 7
    app.nor[0x1e007] = (1 << 7) | (1 << 2)
    now = 0x6b043063
    app.write32(0x4002105c, 0x8103)
    app.write32(0x40002818, now >> 16)
    app.write32(0x4000281c, now & 0xffff)
    for slot in range(64):
        address = REPORTS + slot * 256
        record = history_page(0x7fffffc0 + slot, frame((">Report %02d" % slot).encode()))
        app.nor[address:address + 256] = record
    assert read_history(app, 0) == (b"N0CALL-7", b">Report 63", 7)
    assert read_history(app, 0, 63) == (b"N0CALL-7", b">Report 00", 7)
    assert read_history(app, 0, 64) is None

    app.menu(1, "后台包")
    mutations.clear()
    app.set_value("gScreenToDisplay", 0)
    app.event(OPEN)
    for info in (b":K1XYZ-6  :OTHER SSID", b":K1XYZ-7  :ack7", b">NEW", b":K1XYZ-7  :HELLO{7"):
        feed(app, afsk(frame(info)))
    assert not mutations
    app.event(CLOSE)
    app.call("APP_Update")
    assert read_history(app, 0) == (b"N0CALL-7", b">NEW", 7)
    assert read_history(app, 0, 63) == (b"N0CALL-7", b">Report 01", 7)
    assert struct.unpack_from("<I", app.nor, REPORTS)[0] == 0
    assert read_history(app, 1) == (b"N0CALL-7", b":K1XYZ-7  :HELLO{7", 2)
    assert read_history(app, 1, 1) is None
    assert app.nor[INBOX:INBOX + 256] == history_page(0, frame(b":K1XYZ-7  :HELLO{7"), kind=2, timestamp=now)
    assert not any(OUTBOX <= address < 0x2e000 for address in mutations)
    app.set_value("gScreenToDisplay", 1)
    app.menu(0, "收件箱")
    labels = app.visible_text()
    assert "记录 1" in labels and "N0CALL-7" in labels and "HELLO{7" in "".join(labels), labels
    app.menu(0, "发件箱")
    assert "无记录" in app.visible_text()
    print("Resident APRS history: stock records, sequence rollover, carrier-idle commit, SSID and receipt filters passed")


def beacon_nor():
    nor = tx_fixture()
    nor.extend(b"\xff" * (0xa6000 - len(nor)))
    begin = 0x1e000
    nor[begin:begin + 0xa0] = b"\0" * 0xa0
    nor[begin + 5] = 1
    struct.pack_into("<H", nor, begin + 12, 300)
    nor[begin + 14] = 7
    struct.pack_into("<3I", nor, begin + 0x14, 1000, 31459900, 109552300)
    nor[begin + 0x20:begin + 0x22] = b"NE"
    nor[begin + 0x28:begin + 0x2e] = b"N0CALL"
    nor[begin + 0x30:begin + 0x34] = b"APRS"
    nor[begin + 0x38:begin + 0x3f] = b"WIDE1-1"
    nor[begin + 0x70:begin + 0x74] = b"TEST"
    nor[0xa4b00:0xa4b02] = b"/>"
    return nor


class Beacon(Transceiver):
    def __init__(self, elf, nor):
        super().__init__(elf, nor)
        self.cpu.mem_map(0xe000e000, 0x1000)
        self.set_value("SystemCoreClock", 48000000)
        self.write_word(TIM16 + 0x2c, 123)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.disable_irq, begin=NVIC + 0x80, end=NVIC + 0x80)
        self.tick(5)

    def read_word(self, address):
        return struct.unpack("<I", self.cpu.mem_read(address, 4))[0]

    def disable_irq(self, _cpu, _access, _address, _size, mask, _context):
        self.write_word(NVIC, self.read_word(NVIC) & ~mask)

    def request(self):
        self.call("MAIN_ProcessKeys", 23, 1, 0)
        assert not self.call("K10_TX_Active")
        self.call("MAIN_ProcessKeys", 23, 0, 0)

    def interrupt(self):
        self.write_word(TIM16 + 0x10, 1)
        self.call("TIM16_IRQHandler")

    def restored(self):
        self.receive_restored()
        assert not self.read_word(TIM16) and self.read_word(TIM16 + 0x2c) == 123
        assert not self.read_word(NVIC) & (1 << 21)


def verify_message(elf):
    nor = beacon_nor()
    nor[0x1e004] = 1
    nor[0x1302e] = 9
    app = Beacon(elf, nor)
    has_history = "aprs_history_read" in app.symbols
    model_nor_writes(app)
    app.call("ProcessKey", 23, 1, 0)
    assert app.value("gScreenToDisplay") == 0 and not app.pa_enabled
    app.call("ProcessKey", 23, 0, 0)
    assert app.value("gScreenToDisplay") == 1 and app.value("gIsInSubMenu") and not app.pa_enabled

    def keys(*sequence):
        for key in sequence:
            app.call("MENU_ProcessKeys", key, 1, 0)

    def title():
        pointer = app.call("K10_APRS_EditorTitle")
        return bytes(app.cpu.mem_read(pointer, 16)).split(b"\0", 1)[0].decode("gb2312")

    keys(10, 10)
    assert title() == "呼号错误"
    keys(2, 1, 2, 2, 1, 1, 7, 7, 7, 7, 7, 10)
    assert title() == "正文"
    keys(4, 4, 11, 4, 4, 4, 10)
    assert title() == "菜单键发送"

    app.set_value("gSerialConfigCountDown_500ms", 1)
    keys(10)
    assert not app.pa_enabled and title() == "发射受限"
    app.set_value("gSerialConfigCountDown_500ms", 0)
    keys(10)
    assert app.pa_enabled and title() == "发送中"
    app.tick(5)
    app.key = 13
    app.tick()
    app.key = 19
    app.restored()
    assert title() == "已取消"
    assert not has_history or read_history(app, 2) is None

    keys(10)
    assert app.pa_enabled
    app.tick(5)
    info = b":A1B-7    :HI{1"
    payload = frame(info)
    expected = tone_words(payload)
    for index, word in enumerate(expected):
        app.interrupt()
        assert app.registers[0x71] == (word if index + 1 < len(expected) else 0), index
        if index % 12 == 11:
            app.tick()
    app.tick()
    app.restored()
    app.call("APP_Update")
    assert title() == "已发送"
    if has_history:
        assert read_history(app, 2) == (b"A1B-7", info, 2)
        assert app.nor[OUTBOX:OUTBOX + 256] == history_page(0, payload, b"A1B-7", 2)
    print(f"Resident APRS SMS: panel edit, send interlocks, cancel and {len(expected)} on-air bits passed")
    if "K10_TX_SendCpsPacket" in app.symbols:
        verify_usb_message(elf)


def verify_usb_message(elf):
    class UsbBeacon(USB, Beacon):
        pass

    app = UsbBeacon(elf, beacon_nor())
    packet = frame(b":A1B-7    :HI{1")

    def send(data, *, whiten=True):
        command = struct.pack("<HHH2x", 0x02dd, 132, len(data)) + data.ljust(128, b"\0")
        app.feed(cps_frame(command, whiten=whiten))
        command, length, result = struct.unpack("<HHB3x", cps_body(USB.reply(app), whiten=whiten))
        assert (command, length) == (0x02de, 4)
        return result == 0

    assert not send(packet, whiten=False)
    app.feed(cps_frame(hello()))
    assert cps_body(USB.reply(app))[4:14] == b"8.01.F4HWN"
    assert not send(packet[:-1] + bytes([packet[-1] ^ 1]))
    app.no_pa()
    assert send(packet) and app.pa_enabled
    app.tick(5)
    expected = tone_words(packet)
    for index, word in enumerate(expected):
        app.interrupt()
        assert app.registers[0x71] == (word if index + 1 < len(expected) else 0)
        if index % 12 == 11:
            app.tick()
    app.tick()
    app.restored()
    print(f"Resident APRS USB: HELLO, ACK, bad FCS rejection and {len(expected)} transmitted bits passed")


def verify_tx(elf):
    nor = beacon_nor()
    nor[0x1302e:0x13030] = b"\0\x08"
    app = Beacon(elf, nor)
    # The native K10 TX handler is available with empty overlay slots.
    assert app.call("ACTION_IsAvailable", 23)
    app.request()
    app.no_pa()
    app.call("MAIN_ProcessKeys", 23, 1, 1)
    assert app.pa_enabled
    app.call("MAIN_ProcessKeys", 23, 0, 1)
    assert app.pa_enabled
    app.ptt(True)
    app.call("APP_Update")
    app.restored()

    app = Beacon(elf, beacon_nor())
    app.request()
    assert app.pa_enabled and app.registers[0x30] == 0xc3fa and app.registers[0x50] == 0xbb18
    assert app.read_word(TIM16 + 0x28) == 15 and app.read_word(TIM16 + 0x2c) == 2499
    app.tick(4)
    assert not app.read_word(TIM16)
    app.tick()
    assert app.read_word(TIM16) == 1 and app.read_word(NVIC) & (1 << 21)
    packet = frame(b"!3145.99N/10955.23E>000/000/A=003280TEST")
    expected = tone_words(packet)
    start = len(app.rf_writes)
    for index, word in enumerate(expected):
        start = len(app.rf_writes)
        app.interrupt()
        assert all(reg == 0x71 for reg, _ in app.rf_writes[start:])
        assert app.registers[0x71] == (word if index + 1 < len(expected) else 0), index
        if index % 12 == 11:
            app.tick()
    app.tick()
    app.restored()
    start = len(app.rf_writes)
    app.interrupt()
    assert len(app.rf_writes) == start

    for fault in ("ptt", "exit", "usb", "stall"):
        app = Beacon(elf, beacon_nor())
        app.request()
        app.tick(5)
        assert app.pa_enabled
        if fault == "ptt":
            app.ptt(True)
        elif fault == "exit":
            app.key = 13
        elif fault == "usb":
            app.set_value("gSerialConfigCountDown_500ms", 1)
        else:
            app.set_value("gGlobalSysTickCounter", app.value("gGlobalSysTickCounter") + 800)
        app.tick()
        app.restored()

    nor = beacon_nor()
    nor[9] = 1
    nor[0x1e009:0x1e00c] = b"\1\0\0"
    struct.pack_into("<I", nor, 0x1e0a8, 14600000)
    app = Beacon(elf, nor)
    app.request()
    assert app.pa_enabled and app.frequency == 14600000 and app.registers[0x43] == 0x4048
    app.ptt(True)
    app.call("APP_Update")
    app.restored()

    struct.pack_into("<I", nor, 0x1e0a8, 12500000)
    app = Beacon(elf, nor)
    app.request()
    app.no_pa()
    assert app.read_word(TIM16 + 0x2c) == 123
    for source in (0, 2):
        nor = beacon_nor()
        nor[0x1e005] = source
        app = Beacon(elf, nor)
        app.request()
        app.no_pa()
    nor = beacon_nor()
    nor[0x1e005] = 2
    app = Beacon(elf, nor)
    handshake = struct.pack("<12x4s3I", b"\x01NE\0", 31459900, 109552300, 1000)
    app.cpu.mem_write(0x20003600, handshake)
    app.call("K10_APRS_CompanionPosition", 0x20003600)
    app.request()
    assert app.pa_enabled
    app.ptt(True)
    app.call("APP_Update")
    app.restored()
    print(f"Resident APRS TX: {len(expected)} AX.25/NRZI timer bits, presets, position sources and interruption passed")

    nor = beacon_nor()
    struct.pack_into("<H", nor, 0x1e022, 1)
    nor[0x1e003] = 3
    app = Beacon(elf, nor)
    app.tick(100)
    app.no_pa()
    app.tick()
    assert app.pa_enabled
    app.ptt(True)
    app.call("APP_Update")
    app.restored()
    app.ptt(False)
    app.request()
    assert not app.pa_enabled
    app.tick(299)
    assert not app.pa_enabled
    app.tick()
    assert app.pa_enabled
    app.ptt(True)
    app.call("APP_Update")
    app.restored()

    nor[0x1e024] = 2
    app = Beacon(elf, nor)
    app.tick(220)
    app.no_pa()
    print("Resident APRS beacon schedule: interval, shared guard time and invalid automatic settings passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--tx", action="store_true")
    parser.add_argument("--stock", type=Path, help="compare RX history with this Chinese 8.01.49 CPS image")
    parser.add_argument("--research", type=Path, help="archive containing the stock instruction replay tools")
    args = parser.parse_args()
    if bool(args.stock) != bool(args.research) or (args.tx and args.stock):
        parser.error("--stock and --research are used together in receive mode")
    if args.tx:
        verify_tx(args.elf)
        verify_message(args.elf)
    else:
        verify_rx(args.elf)
        verify_history(args.elf)
        if args.stock:
            verify_stock_rx(args.elf, args.stock, args.research)
