#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check K10ProApps uploads and deletion against the linked USB runtime."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_CODE

from replay_resident_cps import USB, body, frame, hello, model_nor_writes, read
from replay_resident_rx import Receiver


ORIGINAL_END = 0x200000
APP_END = 0x260000
SLOT_BASE = 0x204000
COMMIT_MARKER = 0x201010
SLOT_SIZE = 8192
CHUNK = 128
WORKBENCH_HELLO = hello()[:-4] + b"K10A"


def image_for(package):
    packed = package.read_bytes()
    magic, version, family, api, code = struct.unpack_from("<4sHBBI", packed)
    assets, = struct.unpack_from("<H", packed, 60)
    assert (magic, version, family) == (b"FAP1", 1, 1) and 1 <= api <= 4
    assert len(packed) == 64 + code + assets and 2 <= code <= 4096 and assets <= 3840
    image = bytearray(b"\xff" * SLOT_SIZE)
    image[:64] = packed[:64]
    image[256:256 + assets] = packed[64 + code:]
    image[4096:4096 + code] = packed[64:64 + code]
    return image


def transmit(app, command, payload):
    app.feed(frame(struct.pack("<HH", command, len(payload)) + payload, whiten=False))
    packet = body(app.reply(), whiten=False)
    assert struct.unpack_from("<HH", packet) == (command + 1, len(packet) - 4)
    assert packet[4] == payload[0]
    return packet[5], packet[6:]


def connect(elf, nor, *, programmed=None, jedec=0x684016):
    app = USB(elf, nor)
    mutations = model_nor_writes(app, programmed=programmed, jedec=jedec)
    app.feed(frame(WORKBENCH_HELLO, whiten=False))
    reply = body(app.reply(), whiten=False)
    assert reply[4:9] == b"K10F4" and reply[20:22] == b"\1\0"
    return app, mutations


def install(app, index, image):
    slot = bytes([index])
    assert transmit(app, 0x0782, slot) == (0, b"")
    for offset in range(0, SLOT_SIZE, CHUNK):
        payload = struct.pack("<BH", index, offset) + image[offset:offset + CHUNK]
        assert transmit(app, 0x0784, payload) == (0, b"")
    assert transmit(app, 0x0786, slot) == (0, b"")


def launch(elf, nor, count):
    # Execute the actual Thumb code and UI. Model the display transfers,
    # crystal waits, the Si4732 replies and keyboard release.
    snapshot = bytearray(nor)
    snapshot[0x1301c] = snapshot[0x13027] = 0
    original = bytes(snapshot[:ORIGINAL_END])
    panel = Receiver(elf, snapshot)
    panel.cpu.mem_map(0x40000000, 0x30000)
    panel.cpu.mem_map(0xe000e000, 0x1000)
    panel.cpu.mem_map(0x1fff3000, 0x1000)
    for name in ("ST7565_BlitFullScreen", "ST7565_BlitStatusLine", "ST7565_BlitLine",
                 "ST7565_BlitPage", "BOARD_ADC_GetBatteryInfo", "APP_WaitKeyRelease", "BK1080_Init",
                 "BK1080_Init0", "BK1080_Mute", "BK1080_SetFrequency"):
        if name in panel.symbols:
            panel.ignore(name)
    model_nor_writes(panel)
    keys = iter(())
    panel.ignore("KEYBOARD_GetKey", lambda: next(keys, 19))
    panel.ignore("si4732_app_io", lambda: 1)
    panel.ignore("si4732_power_down", lambda: 1)

    launches = []
    panel.cpu.hook_add(UC_HOOK_CODE, lambda *_: launches.append(1), begin=0x20000280, end=0x20000280)
    for slot in range(count):
        keys = iter((19, 13, 19))
        assert panel.call("APP_LaunchOverlay", slot, limit=25_000_000) == 0
    assert len(launches) == count
    assert snapshot[:ORIGINAL_END] == original


def verify(elf, nor, packages):
    original = bytes(nor[:ORIGINAL_END])
    interrupted = []

    def capture_commit(address):
        if address == COMMIT_MARKER and not interrupted:
            interrupted.append(bytearray(nor))

    app, mutations = connect(elf, nor, programmed=capture_commit)
    assert transmit(app, 0x0780, b"\0") == (0, b"\xff" * 64)
    for i, package in enumerate(packages):
        image = image_for(package)
        install(app, i, image)
        assert app.call("APP_SlotInfo", i, 0) == 0
        assert transmit(app, 0x0780, bytes([i])) == (0, image[:64])
        for offset in range(0, SLOT_SIZE, CHUNK):
            assert transmit(app, 0x078a, struct.pack("<BH", i, offset)) == (0, image[offset:offset + CHUNK])
        assert nor[SLOT_BASE + i * SLOT_SIZE:SLOT_BASE + (i + 1) * SLOT_SIZE] == image
    launch(elf, nor, len(packages))

    pending, = interrupted
    assert pending[SLOT_BASE:SLOT_BASE + SLOT_SIZE] == b"\xff" * SLOT_SIZE
    restart, recovery_writes = connect(elf, pending)
    assert restart.call("K10_APP_Recover", limit=5_000_000) == 1
    assert pending[SLOT_BASE:SLOT_BASE + SLOT_SIZE] == image_for(packages[0])
    assert pending[:ORIGINAL_END] == original

    # A reopened USB session cannot finish a previous connection's upload.
    assert transmit(app, 0x0782, b"\0") == (0, b"")
    assert transmit(app, 0x0784, b"\0\0\0" + b"\xff" * CHUNK) == (0, b"")
    assert transmit(app, 0x0786, b"\0")[0] != 0
    assert transmit(app, 0x0780, b"\0") == (0, image_for(packages[0])[:64])
    app, new_mutations = connect(elf, nor)
    assert transmit(app, 0x0786, b"\0")[0] != 0
    assert transmit(app, 0x0780, bytes([45]))[0] != 0
    assert transmit(app, 0x0788, b"\0") == (0, b"")
    assert nor[SLOT_BASE:SLOT_BASE + SLOT_SIZE] == b"\xff" * SLOT_SIZE

    app.feed(frame(read(0, 64), whiten=False))
    assert body(app.reply(), whiten=False)[12:] == original[:64]
    app.feed(frame(read(SLOT_BASE, 64), whiten=False))
    assert not app.transfers
    assert nor[:ORIGINAL_END] == original
    assert all(ORIGINAL_END <= address < APP_END for address in [*mutations, *new_mutations, *recovery_writes])
    print(f"K10 Apps USB: {len(packages)} original packages installed, loaded and read back")
    print("K10 Apps USB: delete, session reset, committed upload recovery and original NOR isolation passed")


def verify_faults(elf, nor):
    protected = bytearray(nor)
    protected[0x18000] = 0
    app = USB(elf, protected)
    app.feed(frame(hello()))
    assert not app.transfers
    app.feed(frame(WORKBENCH_HELLO, whiten=False))
    reply = body(app.reply(), whiten=False)
    assert reply[4:9] == b"K10F4" and reply[20:22] == b"\1\1"
    app.feed(frame(read(0, 128), whiten=False))
    assert not app.transfers

    owned = bytearray(nor)
    owned[0x200000] = 0
    app, mutations = connect(elf, owned)
    assert transmit(app, 0x0780, b"\0") == (11, b"\3\x68\x40\x16")
    assert not mutations
    alias, changes = connect(elf, owned, jedec=0xef4015)
    assert transmit(alias, 0x0780, b"\0") == (11, b"\1\xef\x40\x15")
    assert not changes
    print("K10 workbench: protection, foreign App directory and 2 MiB capacity reported without mutation")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("nor", type=Path)
    parser.add_argument("apps", nargs="+", type=Path)
    args = parser.parse_args()
    snapshot = bytearray(args.nor.read_bytes())
    verify_faults(args.elf, snapshot)
    verify(args.elf, snapshot, args.apps)
