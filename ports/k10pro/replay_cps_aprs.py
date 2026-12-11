#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay the wired K8 APRS request through the linked CPS parser and TX path."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident_aprs import Beacon, beacon_nor, frame as ax25
from replay_resident_bluetooth import Bluetooth, DMA, UART
from replay_resident_cps import body, frame, hello, read


def verify(elf):
    app = Beacon(elf, beacon_nor())
    stream = 0x20003800

    def exchange(command):
        app.cpu.mem_write(stream + 154, b"\0\0")
        for octet in frame(command):
            app.call("K10_CPS_Receive", stream, octet)
        size, = struct.unpack("<H", app.cpu.mem_read(stream + 154, 2))
        return body(bytes(app.cpu.mem_read(stream, size)))

    app.set_value("cdc_acm_k10_open", 1)
    app.call("K10_CPS_Reset", stream, 0)
    assert exchange(hello())[4:14] == b"8.01.F4HWN"
    payload = ax25(b">APRS LOOPBACK")
    request = struct.pack("<HHI", 0x02dd, 132, len(payload)) + payload.ljust(128, b"\0")
    bad = bytearray(request)
    bad[8] ^= 1
    assert exchange(bad) == b"\xde\x02\x04\0\x01\0\0\0"
    app.no_pa()
    assert exchange(request) == b"\xde\x02\x04\0\0\0\0\0"
    assert app.pa_enabled
    app.tick(5)
    for _ in range(2500):
        app.interrupt()
    app.tick()
    assert not app.pa_enabled
    app.press()
    assert app.pa_enabled  # The connected USB port is idle after the packet.
    app.ptt(False)
    app.set_value("cdc_acm_k10_open", 0)
    app.press()
    assert app.pa_enabled
    print("CPS APRS: damaged FCS rejected, valid frame ACKed and modulated, PTT restored when USB closed")


def verify_idle_phone(elf):
    class Radio(Beacon):
        read32, write32 = Beacon.read_word, Beacon.write_word
        bt_tx, ack_dma = Bluetooth.bt_tx, Bluetooth.ack_dma
        packets, take = Bluetooth.packets, Bluetooth.take

        def __init__(self):
            super().__init__(elf, beacon_nor())
            self.bt_wire = bytearray()
            self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.bt_tx, begin=UART + 4, end=UART + 4)
            self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.ack_dma, begin=DMA + 4, end=DMA + 4)

    app = Radio()
    assert app.call("K10_Bluetooth_Start") == 1
    app.packets(frame(hello(phone=True), whiten=False))
    assert app.take(64)[4:12] == b"8.01.49\0"
    app.press()
    assert app.pa_enabled
    app.ptt(False)
    app.tick()
    assert not app.pa_enabled
    app.packets(frame(read(0, 128), whiten=False))
    assert app.take(148)[12:] == app.nor[:128]
    print("CPS Android transport: HELLO before module notification, idle BLE link preserves physical PTT")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    args = parser.parse_args()
    verify(args.elf)
    verify_idle_phone(args.elf)
