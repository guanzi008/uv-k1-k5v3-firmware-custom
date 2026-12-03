#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare the stock alarm sweep and test the resident PA interlocks."""

import argparse
from hashlib import sha256
from pathlib import Path
import sys

from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R7

from replay_resident_tx import Transceiver, tx_fixture

SK1, EXIT = 18, 13


def fixture(mode):
    nor = tx_fixture()
    nor[0x13011], nor[0x13018] = 5, mode
    nor[0x1301a:0x1301c] = b"\x00\x01"  # Stock 350 ms simplex tail.
    return nor


def start(elf, nor):
    app = Transceiver(elf, nor)
    app.tick(5)
    app.call("ProcessKey", SK1, 1, 0)
    assert not app.call("K10_AlarmActive") and not app.pa_enabled
    app.call("ProcessKey", SK1, 0, 0)
    return app


def verify(elf, stock_path, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_tx_signals import TimedStock
    from replay_voice_tx import codeplug

    raw = unpack_firmware(stock_path.read_bytes()).raw
    assert sha256(raw).hexdigest() == STOCK_HASH
    for mode in (0, 1):
        nor = codeplug()
        nor[0x13018], nor[0x13011] = mode, 5
        stock = TimedStock(raw, nor)
        stock.run(0x0800c678, registers=((UC_ARM_REG_R0, 24), (UC_ARM_REG_R1, 0), (UC_ARM_REG_R2, 0)))
        stock.run(0x08008a2c, 0x08008a3c, ((UC_ARM_REG_R5, 0),))

        app = start(elf, fixture(mode))
        assert app.call("K10_AlarmActive") and app.pa_enabled == bool(mode)
        if not mode:
            app.tick(2)
        assert app.registers[0x71] == stock.radio[0x71] == 5162
        app.tick(8 if mode else 7)
        for beat in range(1, 1027):
            stock.events.clear()
            stock.run(0x0800cb80, 0x0800cc6c, ((UC_ARM_REG_R5, 0), (UC_ARM_REG_R4, 1),
                                             (UC_ARM_REG_R7, 0x200023f8)))
            before = len(app.rf_writes)
            app.tick()
            pitch = next(value for reg, value in app.rf_writes[before:] if reg == 0x71)
            expected = next(value for _, reg, value in stock.events if reg == 0x71)
            assert pitch == expected, (mode, beat, pitch, expected)
            if mode and beat == 512:
                assert app.pa_enabled
                app.tick(35)
                assert not app.pa_enabled
                app.tick(2)
            elif mode and beat == 1024:
                assert not app.pa_enabled
                app.tick(10)
                assert app.pa_enabled
            assert app.pa_enabled == bool(stock.radio[0x33] & 32), (mode, beat)
        app.key = EXIT
        app.tick()
        assert not app.call("K10_AlarmActive")
        app.receive_restored()

    locked = fixture(1)
    locked[0x1901a] = 0
    app = start(elf, locked)
    assert not app.call("K10_AlarmActive")
    app.no_pa()

    app = start(elf, fixture(1))
    app.ptt(True)
    app.tick(12)
    assert not app.call("K10_AlarmActive") and not app.pa_enabled
    app.ptt(False)
    app.tick(5)
    app.press()
    assert app.pa_enabled
    app.ptt(False)
    app.tick(45)
    app.receive_restored()
    print("Stock alarm: 1026 pitch ticks per mode, local speaker, RF/local cycle, band lock and PTT cancellation passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--stock", type=Path, required=True)
    parser.add_argument("--research", type=Path, required=True)
    args = parser.parse_args()
    verify(args.elf, args.stock, args.research)
