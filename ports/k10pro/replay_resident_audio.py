#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise PB1 ADC capture, DMA bank ownership and PB0 battery coexistence."""

import argparse
from pathlib import Path
import struct

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident_gnss import GPS

ADC, ADC_DR = 0x40012400, 0x40012450
TIMER, DMA, CONFIG = 0x40014000, 0x40020000, 0x40010008
CH = DMA + 8
LEVEL = 0x20003600


def verify(elf):
    app = GPS(elf)
    app.set_value("gScreenToDisplay", 1)
    app.ignore("SYSTICK_DelayUs")
    app.write32(0x40021040, 1 << 9)
    app.write32(0x40021038, 1)
    app.write32(ADC, 2)
    app.write32(ADC_DR, 2345)
    app.call("BOARD_ADC_GetBatteryInfo", LEVEL, LEVEL + 2)
    assert struct.unpack("<HH", app.cpu.mem_read(LEVEL, 4)) == (2345, 0)
    app.write32(ADC + 8, 1)
    app.write32(ADC + 0x38, 8)
    app.write32(ADC + 0x10, 0x1133)
    app.write32(CONFIG, 0x4b)
    app.write32(TIMER + 0x2c, 99)
    app.write32(CH + 4, 7)

    def ack(_cpu, _access, _address, _size, mask, _context):
        app.write32(DMA, app.read32(DMA) & ~(15 if mask & 1 else mask))

    app.cpu.hook_add(UC_HOOK_MEM_WRITE, ack, begin=DMA + 4, end=DMA + 4)
    app.write32(CH, 1)
    app.menu(True, b"RxADC")
    assert not app.call("K10_Audio_Active") and app.read32(CH) == 1
    app.write32(CH, 0)
    app.menu(True, b"RxADC")
    assert app.call("K10_Audio_Active") and app.read32(TIMER + 0x2c) == 5999
    assert app.read32(TIMER + 4) == 0x20 and app.read32(ADC + 0x38) == 9
    assert app.read32(CH + 4) == 192 and app.read32(CH + 8) == ADC_DR and app.read32(CH) == 0x25a1
    dma_buffer = app.read32(CH + 12)
    app.cpu.mem_write(dma_buffer, struct.pack("<192H", *([1900, 2100] * 96)))
    app.write32(DMA, 4)
    app.call("APP_Update")
    assert app.call("K10_Audio_Peak") > 1000
    app.write32(DMA, 2)
    app.call("APP_Update")
    assert app.call("K10_Audio_Peak") > 1000
    app.write32(ADC_DR, 0)
    app.call("BOARD_ADC_GetBatteryInfo", LEVEL, LEVEL + 2)
    assert struct.unpack("<HH", app.cpu.mem_read(LEVEL, 4)) == (2345, 0)
    app.write32(DMA, 6)
    app.call("APP_Update")
    assert not app.call("K10_Audio_Active") and app.call("K10_Audio_Fault")
    assert app.read32(ADC + 0x38) == 8 and app.read32(ADC + 8) == 1 and app.read32(ADC + 0x10) == 0x1133
    assert app.read32(TIMER + 0x2c) == 99 and app.read32(CH + 4) == 7 and app.read32(CONFIG) == 0x4b
    assert "DMA OVERRUN" in app.visible_text()
    app.menu(True, b"RxADC")
    assert app.call("K10_Audio_Active") and not app.call("K10_Audio_Fault")
    app.set_value("gScreenToDisplay", 0)
    app.call("APP_Update")
    assert not app.call("K10_Audio_Active")
    print("Resident ARM audio: PB1/TIM15 8 kHz, DMA halves and overrun, PB0 cache and peripheral restore passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
