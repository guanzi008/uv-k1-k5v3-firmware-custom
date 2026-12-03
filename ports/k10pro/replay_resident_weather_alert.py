#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare automatic weather search and alert timing with Chinese 8.01.49."""

import argparse
from hashlib import sha256
from pathlib import Path
import struct
import sys

from unicorn.arm_const import UC_ARM_REG_R4, UC_ARM_REG_R5

from replay_resident import BOOKMARK_BASE
from replay_resident_gnss import GPS
from replay_resident_rx import CLOSE, OPEN
from replay_resident_tx import Transceiver, tx_fixture
from replay_resident_weather import Radio

EXIT, MAIN, MENU = 13, 0, 1


class WeatherRadio(Radio):
    def __init__(self, elf, nor):
        super().__init__(elf, nor)
        self.call("APP_Update")

    def poll(self, tick, event=0, acknowledge=False):
        if event:
            self.pending[0x0c].append(1)
            self.pending[0x02].append(event)
        self.set_value("gGlobalSysTickCounter", tick - 1)
        self.call("SysTick_Handler")
        if acknowledge:
            self.call("ProcessKey", EXIT, 1, 0)
        super().tick()
        self.call("APP_Update")
        assert not any(self.pending.values())

    def result(self):
        return 10 * self.frequency, self.settings()[12], self.gate, bool(self.registers[0x33] & 16)


def verify(elf, stock, research):
    sys.path.insert(0, str(research / "v7/tools"))
    from compare_stock import STOCK_HASH
    from fwtool import unpack_firmware
    from replay_startup_channels import fixture
    from replay_watch import FactoryWatch

    raw = unpack_firmware(stock.read_bytes()).raw
    assert sha256(raw).hexdigest() == STOCK_HASH

    def codeplug(mode, sides, enabled=1):
        nor = fixture()
        nor[0x13000] = int(mode == 2)
        nor[0x13003], nor[0x1300b], nor[0x1300c], nor[0x13022] = enabled, 0, mode, 2
        nor[0x20000:0x200a8] = bytes([8, 3]) * 84
        struct.pack_into("<2H", nor, BOOKMARK_BASE, *sides)
        return nor

    def replay(mode, sides, ticks, events=None, acknowledge=None, enabled=1):
        nor = codeplug(mode, sides, enabled)
        original = FactoryWatch(raw, nor)
        app = WeatherRadio(elf, nor)
        last = original.result()
        assert app.result() == last
        changes = []
        for tick in range(1, ticks + 1):
            event = (events or {}).get(tick, 0)
            if tick == acknowledge:
                original.run(0x0800857c, 0x080085ec, [(UC_ARM_REG_R4, 18), (UC_ARM_REG_R5, 0)])
            original.poll(event)
            expected = original.result()
            if ticks > 19000 and 100 < tick < 19000 and tick % 100 and not event and last == expected:
                # Run every stock tick. Skip quiet spans only on the candidate.
                continue
            app.poll(tick, event, tick == acknowledge)
            actual = app.result()
            assert expected == actual, (mode, sides, tick * 10, expected, actual)
            if tick == 85 and app.call("K10_WeatherAlert"):
                assert "告警".encode("gb2312") in app.labels()
            if expected != last:
                changes.append((tick * 10, *expected))
            last = expected
        assert not app.writes
        return changes

    single = replay(0, (1014, 15), 160)
    mixed = replay(1, (1013, 15), 240)
    replay(2, (15, 1013), 240)
    both = replay(2, (1011, 1015), 120)
    replay(0, (1014, 15), 80, enabled=0)
    assert single[0][:2] == (500, 163275000)
    assert mixed[0][:3] == (10, 145375000, 1)
    assert both[0][:3] == (10, 162525000, 0)
    ordinary = replay(1, (1013, 15), 250, {3: OPEN, 30: CLOSE})
    assert any(row[0] == 30 and row[2] == 1 and row[3] for row in ordinary)
    assert next(row[0] for row in ordinary if row[0] > 300) == 2300
    brief = replay(0, (1006, 0), 100, {55: OPEN, 65: CLOSE})
    assert not any(row[3] for row in brief)
    timed = replay(0, (1006, 0), 19600, {55: OPEN, 92: CLOSE})
    assert next(row[0] for row in timed if row[3]) == 850
    assert next(row[0] for row in timed if row[0] > 920 and not row[3]) == 190850
    confirmed = replay(0, (1006, 0), 600, {55: OPEN, 92: CLOSE}, acknowledge=94)
    assert any(row[0] == 940 and not row[3] for row in confirmed)
    assert next(row[0] for row in confirmed if row[0] > 940) == 5940

    app = WeatherRadio(elf, codeplug(0, (1006, 0)))
    app.set_value("gSchedulePowerSave", 1)
    app.poll(1)
    assert app.function == 0
    app.poll(50)
    assert app.channel(0) == 1006 and app.frequency == 16240000
    app.set_value("gScreenToDisplay", MENU)
    app.poll(51)
    assert app.frequency == 16255000
    before = bytearray(app.nor[0x13000:0x14000])
    GPS.menu(app, False, "搜气象")
    before[3] = 0
    assert app.nor[0x13000:0x14000] == before
    app.set_value("gScreenToDisplay", MAIN)
    app.poll(200)
    assert app.frequency == 16255000
    app = WeatherRadio(elf, codeplug(0, (1006, 0)))
    app.pending[0x38].append(0)
    app.poll(50)
    assert not app.call("K10_RX_IsTuned") and not app.gate
    app.poll(60)
    assert app.call("K10_RX_IsTuned") and app.frequency == 16247500
    assert app.channel(0) == 1006 and not app.writes

    app = WeatherRadio(elf, codeplug(1, (1013, 15)))
    app.poll(1)
    app.set_value("gScheduleDualWatch", 1)
    app.set_value("gScreenToDisplay", MENU)
    app.poll(2)
    app.poll(100)
    assert app.result()[:2] == (161525000, 0)

    if "K10_TX_Active" in app.symbols:
        nor = tx_fixture()
        nor[0x13003], nor[0x1300c] = 1, 1
        struct.pack_into("<2H", nor, BOOKMARK_BASE, 0, 1006)
        tx = Transceiver(elf, nor)
        tx.call("APP_Update")
        tx.tick()
        assert tx.frequency == 16240000 and not tx.pa_enabled
        tx.press()
        assert tx.frequency == 14552500 and tx.pa_enabled
        tx.ptt(False)
        tx.call("APP_Update")
        assert not tx.pa_enabled and not tx.call("K10_TX_Active") and tx.frequency == 14552500
        tx.tick(6)
        assert tx.frequency == 16240000 and not tx.pa_enabled
        print("Resident weather and PTT: ordinary TX on A, release debounce and weather search on B passed")
    print("Stock weather alert: 500/100 ms steps, mixed and dual A/B, 300 ms carrier, 190 s hold, EXIT and 5 s resume passed")
    print("Resident weather alert: idle sleep interlock, menu pause, stock NOR switch and failed-readback recovery passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--stock", type=Path, required=True)
    parser.add_argument("--research", type=Path, required=True)
    args = parser.parse_args()
    verify(args.elf, args.stock, args.research)
