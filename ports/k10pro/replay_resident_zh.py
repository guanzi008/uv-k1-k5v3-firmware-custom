#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check Chinese panel pixels on the release ELF with both installed font banks."""

import argparse
import json
from pathlib import Path
from zipfile import ZipFile

from replay_resident import RELOAD, Resident
from replay_resident_font import ANCHOR, ATLAS, FACTORY, PAGES, V6, WIDTH
from replay_resident_rx import fixture
from replay_resident_scan import MIX, put_group

FONT_START = 0x50000
FONT_END = 0xb0000
MENU_SPLIT = 48
VALUE_START = 50
VALUE_END = WIDTH - 1
KEY_MENU = 10
GROUP_NAME = "本地中继组"
CHANNEL_NAME = "测试中继"


def font_banks(factory, v6_zip):
    original = fixture()
    original.extend(b"\xff" * (FONT_END - len(original)))
    put_group(original, 1, GROUP_NAME.encode("gb2312"), (0, 0xffff), [0])
    name = CHANNEL_NAME.encode("gb2312")
    original[0x18:0x18 + len(name)] = name
    font = factory.read_bytes()
    assert len(font) == FONT_END - FONT_START
    original[FONT_START:FONT_END] = font
    assert original[ANCHOR:ANCHOR + len(FACTORY)] == FACTORY

    replacement = original.copy()
    with ZipFile(v6_zip) as archive:
        manifest = json.loads(archive.read("manifest.json"))
        for entry in manifest["segments"]:
            start, size = entry["address"], entry["length"]
            data = archive.read(entry["file"])
            assert len(data) == size and FONT_START <= start < start + size <= FONT_END
            replacement[start:start + size] = data
    assert replacement[ANCHOR:ANCHOR + len(V6)] == V6
    return original, replacement


def expected_glyph(nor, char, columns, shift):
    lead, trail = char.encode("gb2312")
    offset = ATLAS + 32 * ((lead - 0xa1) * 94 + trail - 0xa1)
    glyph = nor[offset:offset + 32]
    assert glyph != b"\xff" * 32, (char, hex(offset), "erased")
    pixels = [(glyph[2 + x] | glyph[18 + x] << 8) >> shift for x in range(columns)]
    assert any(pixels), (char, hex(offset), "blank")
    return pixels


def verify_text(panel, text, page, start, end, columns, shift, *, tall=True, center=True):
    address, _ = panel.symbols["gFrameBuffer"]
    frame = bytes(panel.cpu.mem_read(address, WIDTH * PAGES))
    chinese_pitch = (columns if tall else (columns + 1) // 2) + 1
    ascii_pitch = 8 if tall else 7
    width = sum(ascii_pitch if char.isascii() else chinese_pitch for char in text)
    assert width <= end - start, (text, width, end - start)
    x = start + (end - start - width) // 2 if center else start
    for char in text:
        if char.isascii():
            x += ascii_pitch
            continue
        pixels = expected_glyph(panel.nor, char, columns, shift)
        if tall:
            low = bytes(value & 0xff for value in pixels)
            high = bytes(value >> 8 for value in pixels)
            assert frame[(page + 1) * WIDTH + x:(page + 1) * WIDTH + x + columns] == high, (text, char)
        else:
            pairs = zip(pixels[::2], (pixels + [0])[1::2], strict=True)
            low = bytes(sum(1 << row for row in range(8) if (a | b) & (3 << (row * 2)))
                        for a, b in pairs)
        assert frame[page * WIDTH + x:page * WIDTH + x + len(low)] == low, (text, char, page, x)
        x += chinese_pitch


def preview(path, frames):
    from PIL import Image

    gap = 4
    image = Image.new("L", (WIDTH * 2 + gap, 64 * 2 + gap), 224)
    for index, frame in enumerate(frames):
        tile = Image.new("L", (WIDTH, 64), 246)
        tile.putdata([20 if frame[y // 8 * WIDTH + x] & (1 << (y % 8)) else 246
                      for y in range(64) for x in range(WIDTH)])
        image.paste(tile, ((index % 2) * (WIDTH + gap), (index // 2) * (64 + gap)))
    image.resize((image.width * 3, image.height * 3), Image.Resampling.NEAREST).save(path)


def verify(elf, factory, v6_zip, preview_path):
    font_inputs = zip(font_banks(factory, v6_zip), ((13, 0), (12, 1)), strict=True)
    for nor, (columns, shift) in font_inputs:
        panel = Resident(elf, nor)
        panel.defaults()
        for vfo in range(2):
            panel.call("RADIO_ConfigureChannel", vfo, RELOAD)
        panel.call("RADIO_SelectVfos")
        for name in ("BACKLIGHT_TurnOn", "BACKLIGHT_SetBrightness", "ST7565_BlitFullScreen",
                     "ST7565_BlitStatusLine", "ST7565_ContrastAndInv"):
            panel.ignore(name)

        titles = panel.menu_names()
        assert titles.pop() == ""
        assert titles[:2] == ["步进", "功率"] and len(set(titles)) == len(titles)
        assert all(label and not label[0].isascii() for label in titles)
        panel.set_value("gMenuListCount", len(titles))
        panel.cpu.mem_write(panel.symbols["gMenuIndices"][0], bytes(range(len(titles))))

        def draw(label, selection=None):
            panel.set_value("gMenuCursor", titles.index(label))
            if selection is None:
                panel.call("MENU_ShowCurrentSetting")
            else:
                panel.set_value("gSubMenuSelection", selection)
            panel.call("UI_DisplayMenu")

        def match(text, page, start=VALUE_START, end=VALUE_END, **style):
            verify_text(panel, text, page, start, end, columns, shift, **style)

        def snapshot():
            status, _ = panel.symbols["gStatusLine"]
            address, size = panel.symbols["gFrameBuffer"]
            return bytes(panel.cpu.mem_read(status, WIDTH) + panel.cpu.mem_read(address, size))

        for i, title in enumerate(titles):
            draw(title)
            match(title, 2, 0, MENU_SPLIT)
            match(titles[i - 1], 1, 0, MENU_SPLIT, tall=False)
            match(titles[(i + 1) % len(titles)], 4, 0, MENU_SPLIT, tall=False)

        draw("按键音", 1)
        match("开", 2)
        settings_frame = snapshot()
        draw("守候", 1)
        panel.call("MENU_ProcessKeys", KEY_MENU, 1, 0)
        assert panel.value("gIsInSubMenu")
        panel.call("UI_DisplayMenu")
        match("守候", 0, 0, MENU_SPLIT)
        match("双守候", 1)
        match("随接收发", 3)
        watch_frame = snapshot()
        panel.set_value("gIsInSubMenu", 0)
        draw("存信道", 0)
        panel.call("MENU_ProcessKeys", KEY_MENU, 1, 0)
        panel.call("MENU_ProcessKeys", KEY_MENU, 1, 0)
        assert panel.value("gAskForConfirmation") == 1
        panel.call("UI_DisplayMenu")
        match("确认？", 5)
        confirm_frame = snapshot()
        panel.set_value("gAskForConfirmation", 0)
        panel.set_value("gIsInSubMenu", 0)

        for tool in ("电码译", "收FT8", "卫星"):
            if tool in titles:
                draw(tool)
                panel.call("MENU_ProcessKeys", KEY_MENU, 1, 0)
                panel.call("MENU_ProcessKeys", 11, 1, 0)  # KEY_UP
                assert panel.value("gIsInSubMenu") and panel.value("gSubMenuSelection") == 1
                panel.call("UI_DisplayMenu")
                match("开", 0, tall=False)
                panel.set_value("gIsInSubMenu", 0)

        draw("信道名", 0)
        match(CHANNEL_NAME, 2)
        draw("扫描组", MIX)
        panel.call("MENU_ProcessKeys", KEY_MENU, 1, 0)
        panel.call("MENU_ProcessKeys", KEY_MENU, 1, 0)
        assert panel.value("gScanMixEditorActive")
        panel.call("UI_DisplayMenu")
        match(GROUP_NAME, 3, 70, 114, tall=False)
        panel.set_value("gScanMixEditorActive", 0)
        panel.set_value("gIsInSubMenu", 0)

        if "UI_DisplayReleaseKeys" in panel.symbols:
            panel.call("UI_DisplayReleaseKeys")
            match("请松开按键", 2, 0, VALUE_END)
        panel.call("UI_DisplayScanner")
        match("搜索频率", 1, 2, WIDTH, center=False)
        panel.set_value("gLowBattery", 1)
        panel.call("UI_DisplayMain")
        match("电量不足", 2, 9, 118)
        match("按退出键", 6, 9, 118, tall=False)
        panel.set_value("gLowBattery", 0)

        draw("定位")
        match("关", 0)
        if preview_path and shift == 0:
            preview(preview_path, [settings_frame, watch_frame, confirm_frame, snapshot()])
    print(f"Resident Chinese UI: {len(titles)} menu titles on both factory and v6 atlases, "
          "two-line options, confirmation, Chinese names, scanner and main prompts passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--factory-font", type=Path, required=True)
    parser.add_argument("--v6-fonts", type=Path, required=True)
    parser.add_argument("--preview", type=Path)
    args = parser.parse_args()
    verify(args.elf, args.factory_font, args.v6_fonts, args.preview)
