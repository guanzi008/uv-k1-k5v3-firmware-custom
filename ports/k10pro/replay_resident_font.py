#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check F4HWN framebuffer output for GB2312 names and damaged glyphs."""

import argparse
from pathlib import Path

from replay_resident import Resident

ATLAS, ANCHOR = 0x56c00, 0x96a22
FACTORY = bytes.fromhex("c0 7c 54 d6 54 7c c0 48")
V6 = bytes.fromhex("80 f0 98 f0 80 80 d0 b0")
GLYPH = ATLAS + ((0xd6 - 0xa1) * 94 + 0xd0 - 0xa1) * 32
WIDTH, PAGES = 128, 7


def verify(elf):
    nor = bytearray(b"\xff" * 0xa0000)
    nor[24:29] = b"A\xd6\xd0Z\0"
    nor[0x16000:0x16003] = b"\xd6\xd0\0"
    app = Resident(elf, nor)
    frame, size = app.symbols["gFrameBuffer"]
    assert size == WIDTH * PAGES
    glyph = bytearray(32)
    glyph[2:5] = b"\x80\x04\x02"
    glyph[19] = 0x04
    nor[GLYPH:GLYPH + 32] = glyph

    def get(page, x, count):
        return bytes(app.cpu.mem_read(frame + page * WIDTH + x, count))

    nor[ANCHOR:ANCHOR + 8] = FACTORY
    ascii_a = 0x56600 + 14 * (ord("A") - 0x21)
    large = bytes(range(1, 15))
    nor[ascii_a:ascii_a + 14] = large
    assert app.call("K10_FONT_ChannelName", 0, 33, 0, 0, 1)
    assert get(0, 33, 7) == large[:7] and get(1, 33, 7) == large[7:]
    assert get(0, 41, 3) == b"\x80\x04\x02"
    assert get(1, 41, 3) == b"\0\x04\0"

    nor[ANCHOR:ANCHOR + 8] = V6
    app.cpu.mem_write(frame, bytes(size))
    assert app.call("K10_FONT_ChannelName", 0, 36, 0, 3, 0)
    assert get(3, 43, 2) == b"\x19\x01"
    assert not any(get(4, 0, WIDTH))

    app.cpu.mem_write(frame, bytes(size))
    assert app.call("K10_FONT_GroupName", 1, 40, 80, 2, 1)
    assert get(2, 53, 3) == b"\x40\x02\x01"
    assert get(3, 53, 3) == b"\0\x02\0"

    app.cpu.mem_write(frame, bytes(size))
    assert app.call("K10_FONT_ChannelName", 0, 120, 0, 5, 1)
    assert any(get(5, 120, 8)) and not any(get(6, 0, 120))
    assert not app.call("K10_FONT_ChannelName", 0, 32, 0, 6, 1)
    assert not app.call("K10_FONT_ChannelName", 999, 32, 0, 0, 1)
    nor[GLYPH:GLYPH + 32] = b"\xff" * 32
    app.cpu.mem_write(frame, bytes(size))
    assert app.call("K10_FONT_GroupName", 1, 3, 0, 0, 1)
    assert any(get(0, 3, 8)) and get(0, 3, 8) != b"\xff" * 8
    print("Resident ARM font: factory/v6 atlas, mixed names, clipping, compact layout and erased glyph passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
