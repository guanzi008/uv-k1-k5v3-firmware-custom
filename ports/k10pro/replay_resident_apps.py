#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check K10ProApps uploads and deletion against the linked USB runtime."""

import argparse
from pathlib import Path
import struct
from zlib import crc32

from unicorn import UC_HOOK_CODE

from replay_resident_band_gpio import BOYA, NorSpi
from replay_resident_cps import USB, body, frame, hello, model_nor_writes, read, write
from replay_resident_rx import GPIOA, Receiver


ORIGINAL_END = 0x200000
APP_END = 0x260000
JOURNAL_END = 0x264000
NOR_END = 0x400000
INIT_MARKER = 0x3ff000
INIT_SIGNATURE = b"K10F4-UPPER-1".ljust(16, b"\0")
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


class InitNor(NorSpi):
    def __init__(self, *args, interrupted_at=None, **kwargs):
        super().__init__(*args, **kwargs)
        self.interrupted_at = interrupted_at

    def select(self, *event):
        previous = len(self.addresses)
        super().select(*event)
        if len(self.addresses) != previous and self.addresses[-1] == self.interrupted_at:
            # Model a cut in the command that leaves some bits unchanged.
            address = self.interrupted_at + (8 if self.interrupted_at == INIT_MARKER else 0)
            self.radio.nor[address] = 0xff if self.interrupted_at == INIT_MARKER else 0


def initialize(elf, nor, **fault):
    app = USB(elf, nor)
    app.cpu.mem_map(0x40000000, 0x30000)
    app.cpu.mem_map(GPIOA, 0x2000)
    app.cpu.mem_map(0xe000e000, 0x1000)
    app.ignore("SYSTEM_DelayMs")
    messages = []
    app.ignore("ST7565_BlitFullScreen", lambda: messages.append(1) or 0)
    spi = InitNor(app, **fault)
    app.call("PY25Q16_Init")
    app.call("PY25Q16_K10InitializePrivate", app.symbols["show_nor_initialization"][0] | 1,
             limit=30_000_000)
    return app, spi.addresses, len(messages)


def verify_first_boot(elf, snapshot):
    original = bytes(snapshot[:ORIGINAL_END])
    dirty = original + b"\x00" * (NOR_END - ORIGINAL_END)
    cleaned = original + b"\xff" * (INIT_MARKER - ORIGINAL_END) + INIT_SIGNATURE + b"\xff" * (0x1000 - 16)
    blocks = list(range(ORIGINAL_END, NOR_END, 0x10000))

    nor = bytearray(dirty)
    app, commands, messages = initialize(elf, nor)
    assert messages == 1 and commands == [*blocks, INIT_MARKER] and nor == cleaned
    assert app.call("PY25Q16_K10PrivateInitFailed") == 0
    app.feed(frame(WORKBENCH_HELLO, whiten=False))
    assert body(app.reply(), whiten=False)[4:9] == b"K10F4"
    assert transmit(app, 0x0780, b"\0") == (0, b"\xff" * 64)
    _, commands, messages = initialize(elf, nor)
    assert not commands and not messages and nor == cleaned

    for cut in (blocks[1], INIT_MARKER):
        nor = bytearray(dirty)
        app, commands, messages = initialize(elf, nor, interrupted_at=cut)
        assert commands[-1] == cut and messages == 1 and nor[:ORIGINAL_END] == original
        assert app.call("PY25Q16_K10PrivateInitFailed") == 1
        assert nor[INIT_MARKER:INIT_MARKER + 16] != INIT_SIGNATURE
        app.feed(frame(WORKBENCH_HELLO, whiten=False))
        assert body(app.reply(), whiten=False)[4:9] == b"K10F4"
        assert transmit(app, 0x0780, b"\0") == (11, b"\6\x68\x40\x16")
        assert app.call("K10_MEMORY_Recover") == 0
        _, commands, messages = initialize(elf, nor)
        assert commands == ([*blocks[1:], INIT_MARKER] if cut != INIT_MARKER else [blocks[-1], INIT_MARKER])
        assert messages == 1 and nor == cleaned

    for fault in ({"jedec": b"\x68\x40\x15"}, {"protected": True}):
        nor = bytearray(dirty)
        app, commands, _ = initialize(elf, nor, **fault)
        assert app.call("PY25Q16_K10PrivateInitFailed") == 1 and not commands and nor == dirty

    # Capture a genuine stock-data transaction before it updates CH999.
    nor = bytearray(snapshot)
    pending = []
    cps = USB(elf, nor, dtr=False)
    model_nor_writes(cps, programmed=lambda addr: pending.append(bytearray(nor)) if addr == 0x261024 else None)
    cps.feed(frame(hello()))
    assert body(cps.reply())[4:14] == b"8.01.F4HWN"
    record = struct.pack("<I", 43507500) + bytes(60)
    cps.feed(frame(write(998 * 64, record)))
    assert body(cps.reply()) == struct.pack("<HHI", 0x02c6, 4, 998 * 64)
    nor, = pending
    assert nor[:ORIGINAL_END] == original
    journal = bytes(nor[APP_END:JOURNAL_END])
    nor[JOURNAL_END:INIT_MARKER] = b"\0" * (INIT_MARKER - JOURNAL_END)
    app, commands, _ = initialize(elf, nor)
    assert commands[:12] == list(range(JOURNAL_END, 0x270000, 0x1000))
    assert nor[:ORIGINAL_END] == original and nor[APP_END:JOURNAL_END] == journal
    assert all(addr >= JOURNAL_END for addr in commands)
    assert app.call("K10_MEMORY_Recover", limit=10_000_000) == 1
    assert nor[998 * 64:999 * 64] == record
    print("K10 first boot: full upper-half erase, untouched factory half, power cuts, protected or 2 MiB NOR and CPS recovery passed")


def install(app, index, image):
    slot = bytes([index])
    assert transmit(app, 0x0782, slot) == (0, b"")
    for offset in range(0, SLOT_SIZE, CHUNK):
        payload = struct.pack("<BH", index, offset) + image[offset:offset + CHUNK]
        assert transmit(app, 0x0784, payload) == (0, b"")
    assert transmit(app, 0x0786, slot) == (0, b"")


def panel_for(elf, nor, read_key, *, programmed=None):
    # Execute the actual Thumb code and UI. Model the display transfers,
    # crystal waits, the Si4732 replies and keyboard release.
    panel = Receiver(elf, nor)
    panel.cpu.mem_map(0x40000000, 0x30000)
    panel.cpu.mem_map(0xe000e000, 0x1000)
    panel.cpu.mem_map(0x1fff3000, 0x1000)
    for name in ("ST7565_BlitFullScreen", "ST7565_BlitStatusLine", "ST7565_BlitLine",
                 "ST7565_BlitPage", "BOARD_ADC_GetBatteryInfo", "APP_WaitKeyRelease", "BK1080_Init",
                 "BK1080_Init0", "BK1080_Mute", "BK1080_SetFrequency"):
        if name in panel.symbols:
            panel.ignore(name)
    writes = model_nor_writes(panel, programmed=programmed)
    panel.ignore("KEYBOARD_GetKey", read_key)
    panel.ignore("si4732_app_io", lambda: 1)
    panel.ignore("si4732_power_down", lambda: 1)
    return panel, writes


def launch(elf, nor, count):
    snapshot = bytearray(nor)
    snapshot[0x1301c] = snapshot[0x13027] = 0
    original = bytes(snapshot[:ORIGINAL_END])
    keys = iter(())
    panel, _ = panel_for(elf, snapshot, lambda: next(keys, 19))
    launches = []
    panel.cpu.hook_add(UC_HOOK_CODE, lambda *_: launches.append(1), begin=0x20000280, end=0x20000280)
    for slot in range(count):
        keys = iter((19, 13, 19))
        assert panel.call("APP_LaunchOverlay", slot, limit=25_000_000) == 0
    assert len(launches) == count
    assert snapshot[:ORIGINAL_END] == original


def verify_interfaces(elf, nor, cwmem, editor, vfo_test):
    nor[0x13008], nor[0x1900a] = 1, 0  # Permit live VFO operation.
    nor[0x1301c] = nor[0x13027] = 0
    original = bytes(nor[:ORIGINAL_END])
    app, _ = connect(elf, nor)
    assert app.call("APP_GetCapabilities") & 0x420 == 0x420
    app.feed(frame(WORKBENCH_HELLO, whiten=False))
    assert struct.unpack_from("<I", body(app.reply(), whiten=False), 22)[0] & 0x420 == 0x420
    for index, package in enumerate((cwmem, editor, vfo_test)):
        install(app, index, image_for(package))
    editor_script = (11, 19, 10, 19, 2, 19, 10, 19, 13, 19)  # Message 9 → edit → A → save → exit.
    before = bytes(nor)
    pending = []
    keys = iter(editor_script)
    panel, writes = panel_for(elf, nor, lambda: next(keys, 19),
                             programmed=lambda address: pending.append(bytearray(nor)) if address == COMMIT_MARKER else None)
    assert panel.call("APP_LaunchOverlay", 1, limit=25_000_000) == 0
    assert nor[:ORIGINAL_END] == original
    assert nor[SLOT_BASE + SLOT_SIZE:] == before[SLOT_BASE + SLOT_SIZE:]
    assert all(ORIGINAL_END <= address < SLOT_BASE + SLOT_SIZE for address in writes)
    message = SLOT_BASE + 256 + 14 + 2 * 32
    end = before.index(b"\0", message, message + 32)
    assert nor[message:end + 1] == before[message:end] + b"A"
    assets, expected_crc = struct.unpack_from("<HH", nor, SLOT_BASE + 60)
    assert crc32(nor[SLOT_BASE + 256:SLOT_BASE + 256 + assets]) & 0xffff == expected_crc
    saved, = pending
    assert saved[SLOT_BASE:SLOT_BASE + SLOT_SIZE] == before[SLOT_BASE:SLOT_BASE + SLOT_SIZE]
    recovery, _ = connect(elf, saved)
    assert recovery.call("K10_APP_Recover", limit=5_000_000) == 1
    assert saved == nor

    for fault in ("missing", "duplicate", "bad assets"):
        image = bytearray(before)
        if fault == "missing":
            image[SLOT_BASE:SLOT_BASE + SLOT_SIZE] = b"\xff" * SLOT_SIZE
        elif fault == "duplicate":
            image[SLOT_BASE + 3 * SLOT_SIZE:SLOT_BASE + 4 * SLOT_SIZE] = image[SLOT_BASE:SLOT_BASE + SLOT_SIZE]
        else:
            image[SLOT_BASE + 256 + 109] ^= 1
        unchanged = bytes(image)
        keys = iter(editor_script * 2)
        failed, writes = panel_for(elf, image, lambda: next(keys, 19))
        assert failed.call("APP_LaunchOverlay", 1, limit=25_000_000) == 0
        assert not writes and image == unchanged
    print("K10 App API: CW Mem Edit changed only its target asset, recovered a committed update and refused invalid targets")

    for memory_only, key, rx, tx in (
        (False, 4, 14550000, 14550000),  # One staged VFO survives the second request.
        (False, 8, 14560000, 14500000),
        (True, 4, None, None),
        (False, 5, None, None),  # Reject 3 MHz.
    ):
        image = bytearray(nor)
        image[0x1900a] = memory_only
        unchanged = bytes(image)
        keys = iter((key, 19, 13, 19))
        panel, writes = panel_for(elf, image, lambda: next(keys, 19))
        assert panel.call("APP_LaunchOverlay", 2, limit=25_000_000) == 0
        assert bool(panel.value("gAppVfoExit")) == (rx is not None)
        if rx is not None:
            assert panel.call("app_rx_freq") == rx and panel.call("app_tx_freq") == tx
        assert not writes and image == unchanged
    print("K10 App API: VFO Test applied FM and split to the live VFO, respected memory-only and rejected out-of-range input")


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
    saved = bytes(pending[ORIGINAL_END:APP_END])
    pending[0x280000] = 0
    _, commands, _ = initialize(elf, pending)
    assert commands == [0x280000, INIT_MARKER] and pending[ORIGINAL_END:APP_END] == saved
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
    parser.add_argument("--api-apps", nargs=3, type=Path, metavar=("CW_MEM", "CW_MEM_EDIT", "VFO_TEST"))
    args = parser.parse_args()
    snapshot = bytearray(args.nor.read_bytes())
    verify_faults(args.elf, snapshot)
    verify_first_boot(args.elf, snapshot)
    if args.api_apps:
        verify_interfaces(args.elf, bytearray(snapshot), *args.api_apps)
    verify(args.elf, snapshot, args.apps)
