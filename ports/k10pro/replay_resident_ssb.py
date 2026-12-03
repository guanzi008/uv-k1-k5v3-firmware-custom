#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the linked SSB loader with SPI2/DMA and the PB8/PB9 tuner bus."""

import argparse
from hashlib import sha256
from pathlib import Path
import sys

from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_R0

from replay_resident_band_gpio import CHIP_SELECT, GPIOB, NorSpi
from replay_resident_broadcast import PATCH, SIZE
from replay_resident_gnss import GPS
from replay_resident_rx import CLEAR, GPIOA, IDR, SET
from replay_resident_zh import preview, verify_text

SPI2_CR2 = 0x40003804
DMA_RX = 0x40020044
SCL, SDA = 1 << 8, 1 << 9
SSB_UP = b"\x01\x31\x05"


class PatchNor(NorSpi):
    def __init__(self, radio, corrupt_short_read):
        super().__init__(radio)
        self.corrupt_short_read = corrupt_short_read
        self.reads = []
        radio.cpu.hook_add(UC_HOOK_MEM_WRITE, self.dma, begin=SPI2_CR2, end=SPI2_CR2)

    def select(self, cpu, event, address, size, value, context):
        if address == GPIOA + SET and value & CHIP_SELECT and self.frame and self.frame[0] == 3:
            if len(self.frame) > 4:
                self.reads.append((int.from_bytes(self.frame[1:4], "big"), len(self.frame) - 4))
            self.frame = None
            return
        super().select(cpu, event, address, size, value, context)

    def exchange(self, cpu, event, address, size, value, context):
        super().exchange(cpu, event, address, size, value, context)
        if self.frame[0] == 3 and len(self.frame) > 4:
            offset = int.from_bytes(self.frame[1:4], "big") + len(self.frame) - 5
            self.result = self.radio.nor[offset]
            if self.corrupt_short_read and offset == PATCH + 32:
                self.result = 0xff

    def dma(self, cpu, _event, _address, _size, value, _context):
        if not value & 2 or not self.frame or self.frame[0] != 3:
            return
        assert len(self.frame) == 4
        offset = int.from_bytes(self.frame[1:4], "big")
        count = self.radio.read32(DMA_RX + 4)
        target = self.radio.read32(DMA_RX + 12)
        assert self.radio.read32(DMA_RX + 8) == SPI2_CR2 + 8
        assert 16 <= count <= 128
        self.reads.append((offset, count))
        cpu.mem_write(target, bytes(self.radio.nor[offset:offset + count]))
        self.radio.set_value("TC_Flag", 1)


class TunerBus:
    def __init__(self, radio, fault):
        self.radio = radio
        self.fault = fault
        self.lines = SCL | SDA
        self.frame = None
        self.commands = []
        self.uploads = []
        self.frequency = 0
        self.stc = False
        self.interrupt_queries = 0
        self.tune_readbacks = 0
        self.elapsed_us = 0
        self.refclk_us = 0
        self.refclk_settle_us = 0
        self.status_pending = False
        self.faults = 0
        for offset in (SET, CLEAR):
            radio.cpu.hook_add(UC_HOOK_MEM_WRITE, self.output, begin=GPIOB + offset, end=GPIOB + offset)
        radio.cpu.hook_add(UC_HOOK_MEM_READ, self.input, begin=GPIOB + IDR, end=GPIOB + IDR)

    def command(self, packet):
        assert packet
        self.commands.append(packet)
        if packet == SSB_UP:
            self.uploads.append(bytearray())
        elif packet[0] in (0x15, 0x16):
            assert self.uploads and not self.status_pending and len(packet) == 8
            self.uploads[-1].extend(packet)
            self.status_pending = True
        elif packet[0] in (0x20, 0x40):
            self.frequency = int.from_bytes(packet[2:4], "big")
            self.stc = False
            self.interrupt_queries = 0
            self.refclk_settle_us = self.elapsed_us - self.refclk_us
        elif packet == b"\x14":
            assert self.frequency and not self.radio.gate
            self.interrupt_queries += 1
            self.stc = self.interrupt_queries >= 3 and self.fault != "tune-timeout"
        elif packet in (b"\x22\x01", b"\x42\x01"):
            assert self.stc and not self.radio.gate
            self.tune_readbacks += 1
            self.stc = False
        elif packet.startswith(b"\x12\x00\x02\x01"):
            self.refclk_us = self.elapsed_us
        elif packet == b"\x11":
            self.status_pending = False
            self.stc = False

    def delay(self):
        self.elapsed_us += self.radio.cpu.reg_read(UC_ARM_REG_R0)
        return 0

    def acknowledge(self):
        if len(self.frame) == 1:
            assert self.frame[0] in (0x22, 0x23), self.frame.hex()
            if self.frame[0] == 0x23:
                if self.fault == "tune-nack" and self.commands and self.commands[-1][0] == 0x40:
                    self.faults += 1
                    return False
                if self.status_pending and self.fault == "status-nack" and not self.faults:
                    self.faults += 1
                    return False
                self.response = self.read_status()
        elif (self.fault in ("write-nack", "locked") and len(self.frame) == 5 and
              self.frame[1] in (0x15, 0x16) and (self.fault == "locked" or not self.faults)):
            self.faults += 1
            return False
        return True

    def read_status(self):
        status = bytes((0x80 | self.stc,))
        if self.status_pending:
            if self.fault == "busy":
                self.faults += 1
                return b"\0"
            self.status_pending = False
            if self.fault == "rejected":
                self.faults += 1
                return b"\xc0"
        if self.commands:
            command = self.commands[-1][0]
            if command == 0x10:
                return b"\x80\x20" + bytes(7)
            if command == 0x40 and self.fault == "tune-rejected":
                return b"\xc0"
            if command in (0x22, 0x42):
                frequency = self.frequency ^ (self.fault == "wrong-frequency")
                return status + b"\0" + frequency.to_bytes(2, "big") + bytes(4)
        return status

    def finish_frame(self):
        if self.frame and self.frame[0] == 0x22 and self.ack:
            self.command(bytes(self.frame[1:]))

    def output(self, _cpu, _event, address, _size, value, _context):
        old = self.lines
        self.lines = (old | value) if address == GPIOB + SET else (old & ~value)
        if old & self.lines & SCL and (old ^ self.lines) & SDA:
            if not self.lines & SDA:
                self.frame, self.edge, self.byte = bytearray(), 0, 0
                self.ack = True
                self.response = b""
            else:
                self.finish_frame()
                self.frame = None
        elif self.frame is not None and self.lines & SCL and not old & SCL:
            number, bit = divmod(self.edge, 9)
            self.sda = bool(self.lines & SDA)
            if self.response:
                index = number - len(self.frame)
                if bit < 8 and 0 <= index < len(self.response):
                    self.sda = bool(self.response[index] & (0x80 >> bit))
            elif bit < 8:
                self.byte = (self.byte << 1) | self.sda
            else:
                self.frame.append(self.byte)
                self.byte = 0
                self.ack = self.ack and self.acknowledge()
                self.sda = not self.ack
            self.edge += 1

    def input(self, _cpu, _event, address, _size, _value, _context):
        lines = self.lines & (SCL | SDA)
        if (self.radio.read32(GPIOB) >> 18) & 3 == 0:
            lines |= SDA
        if self.frame is not None and lines & SCL and not self.sda:
            lines &= ~SDA
        self.radio.write32(address, lines)


class Radio(GPS):
    tuner_model = TunerBus

    def __init__(self, elf, snapshot, fault=None, *, group=1, open_radio=True):
        super().__init__(elf)
        self.nor[:] = snapshot
        self.nor[0x12000] = group
        self.nor[0x13020] = 1
        self.spi = PatchNor(self, fault == "short-read")
        self.bus = self.tuner_model(self, fault)
        self.ignore("SYSTICK_DelayUs", self.bus.delay)
        self.ignore("ST7565_BlitFullScreen")
        self.call("BOARD_GPIO_Init")
        assert self.read32(GPIOB + 4) & (SCL | SDA) == SCL | SDA
        self.call("PY25Q16_Init")
        self.defaults()
        self.call("RADIO_ConfigureChannel", 1, 2)
        self.select(0)
        self.set_value("gScreenToDisplay", 0)
        if open_radio:
            self.call("ACTION_FM")
            self.call("GUI_SelectNextDisplay", self.value("gRequestDisplayScreen"))
            assert self.call("FM_K10Group") == group

    def read_buffer(self, cpu, *args):
        offset = cpu.reg_read(UC_ARM_REG_R0)
        if not PATCH <= offset < PATCH + SIZE:
            super().read_buffer(cpu, *args)

    def advance(self):
        self.call("APP_Update", limit=5000000)

    def finish_upload(self):
        for _ in range(SIZE // 8 + 300):
            if self.gate or not self.call("K10_Broadcast_Active"):
                return
            self.advance()
        raise AssertionError("SSB loader did not finish")

    def capture(self):
        self.call("UI_DisplayFM")
        status, size = self.symbols["gStatusLine"]
        frame, frame_size = self.symbols["gFrameBuffer"]
        return bytes(self.cpu.mem_read(status, size) + self.cpu.mem_read(frame, frame_size))


def verify(elf, nor, stock, research, old, old_tune, output):
    sys.path.insert(0, str(research / "v7/tools"))
    from fwtool import unpack_firmware
    from replay_broadcast import Original, STOCK_HASH

    raw = unpack_firmware(stock.read_bytes()).raw
    assert sha256(raw).hexdigest() == STOCK_HASH
    reference = Original(raw, nor)
    commands = reference.start_mode(2, 150)
    stock_frames = [packet for packet in commands if packet[0] in (0x15, 0x16)]
    stock_tune = next(packet for packet in commands if packet[0] == 0x40)
    patch = nor[PATCH:PATCH + SIZE]
    assert len(stock_frames) == 1979 and b"".join(stock_frames) == patch

    if old:
        for fault in ("short-read", "status-nack"):
            radio = Radio(elf, nor, fault)
            radio.finish_upload()
            assert not radio.gate and "补丁加载失败" in radio.visible_text("UI_DisplayFM")
        print("Previous build reproduced the loading failure with intact NOR and a fault during transfer")
        return
    if old_tune:
        radio = Radio(elf, nor)
        radio.finish_upload()
        assert radio.bus.uploads == [patch] and stock_tune in radio.bus.commands
        assert not radio.bus.interrupt_queries and not radio.bus.tune_readbacks and not radio.gate
        assert "调谐失败" in radio.visible_text("UI_DisplayFM")
        print("Previous build: all 1979 frames accepted and stock 150 kHz LSB tune sent, "
              "then timed out because no GET_INT_STATUS (0x14) was sent")
        return

    frames = []
    errors = {"locked": "补丁无应答", "busy": "补丁超时", "rejected": "芯片拒绝补丁"}
    for fault in (None, "short-read", "status-nack", "write-nack", *errors):
        radio = Radio(elf, nor, fault)
        for _ in range((SIZE + 127) // 128):
            radio.advance()
        assert not radio.gate
        if fault is None:
            frames.append(radio.capture())
            verify_text(radio, "长波", 0, 4, 127, 13, 0, center=False)
            verify_text(radio, "加载补丁", 4, 0, 127, 13, 0)
            digits = frames[-1][128 * 3:128 * 5]
            assert sum(bool(column) for column in digits) >= 40
        radio.finish_upload()
        assert all(16 <= count <= 128 for _, count in radio.spi.reads) and not radio.spi.addresses
        if fault in errors:
            assert not radio.gate and errors[fault] in radio.visible_text("UI_DisplayFM")
            assert len(radio.bus.uploads) == (1 if fault == "rejected" else 2)
        else:
            assert radio.gate and radio.bus.frequency == 150
            assert radio.bus.interrupt_queries == 3 and radio.bus.tune_readbacks == 1
            assert radio.bus.refclk_settle_us >= 10000 and stock_tune in radio.bus.commands
            assert radio.bus.uploads[-1] == patch
            assert len(radio.bus.uploads) == (2 if fault == "write-nack" else 1)
            if fault == "status-nack":
                assert radio.bus.faults == 1
        if fault is None:
            frames.append(radio.capture())

    for group, frequency in ((2, 1125), (3, 11660)):
        radio = Radio(elf, nor, group=group)
        assert radio.gate and radio.bus.frequency == frequency and not radio.bus.uploads
        assert radio.bus.interrupt_queries == 3 and radio.bus.tune_readbacks == 1
        assert radio.bus.refclk_settle_us >= 10000
    frames.append(radio.capture())
    verify_text(radio, "短波", 0, 4, 127, 13, 0, center=False)

    for fault, status, queries, reads in (
        ("tune-timeout", "调谐超时", 1000, 0),
        ("wrong-frequency", "频率回读不符", 3, 1),
        ("tune-rejected", "芯片拒绝调谐", 0, 0),
        ("tune-nack", "调谐无应答", 0, 0),
    ):
        radio = Radio(elf, nor, fault)
        radio.finish_upload()
        assert radio.bus.uploads == [patch] and not radio.gate
        assert radio.bus.interrupt_queries == queries and radio.bus.tune_readbacks == reads
        assert status in radio.visible_text("UI_DisplayFM")
        if fault == "wrong-frequency":
            frames.append(radio.capture())

    corrupt = bytearray(nor)
    corrupt[PATCH + 4] ^= 1
    radio = Radio(elf, corrupt)
    radio.finish_upload()
    assert not radio.gate and not radio.bus.uploads
    assert "补丁校验失败" in radio.visible_text("UI_DisplayFM")
    if output:
        preview(output, frames)
    print("SSB: 1979 stock frames through SPI2/DMA and PB8/PB9, transient read/write recovery, "
          "bounded retries, CTS timeout, chip rejection, CRC, ordinary AM, and large LCD glyphs passed")
    print("Tune: GET_INT_STATUS before verified readback, stock 150 kHz LSB and 1125/11660 kHz AM, "
          "and mute held on timeout, wrong frequency, NACK or tuner ERR")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--nor", type=Path, required=True)
    parser.add_argument("--stock", type=Path, required=True)
    parser.add_argument("--research", type=Path, required=True)
    baseline = parser.add_mutually_exclusive_group()
    baseline.add_argument("--expect-old-rejection", action="store_true")
    baseline.add_argument("--expect-old-tune-failure", action="store_true")
    parser.add_argument("--preview", type=Path)
    args = parser.parse_args()
    verify(args.elf, args.nor.read_bytes(), args.stock, args.research,
           args.expect_old_rejection, args.expect_old_tune_failure, args.preview)
