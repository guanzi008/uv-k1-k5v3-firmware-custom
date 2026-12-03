#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the F+5 panel entry on a real K10 Pro NOR snapshot."""

import argparse
from pathlib import Path

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_R1

from replay_resident_cps import model_nor_writes
from replay_resident_gnss import GPS


def verify(elf, nor):
    original = nor.read_bytes()
    for asleep in (False, True):
        app = GPS(elf)
        app.nor[:] = original
        app.defaults()
        app.call("RADIO_ConfigureChannel", 0, 2)
        app.call("RADIO_ConfigureChannel", 1, 2)
        app.call("RADIO_SelectVfos")
        app.call("RADIO_SetupRegisters", 1)
        expected = app.frequency
        assert expected and app.call("K10_RX_IsTuned")
        if asleep:
            app.call("BK4819_Sleep")
            app.set_value("gRxIdleMode", 1)
            assert not app.registers[0x30]

        samples, labels = [], []
        mutations = model_nor_writes(app)
        for name in ("BACKLIGHT_TurnOn", "BOARD_ADC_GetBatteryInfo", "ST7565_BlitLine",
                     "ST7565_BlitStatusLine", "SYSTICK_DelayUs", "UART_ServiceCommands"):
            app.ignore(name)
        app.ignore("KEYBOARD_GetKey", lambda: 13 if len(samples) >= 144 else 19)

        def rssi(_cpu, *_):
            assert app.registers[0x30], "receiver must be on before the RSSI read"
            assert app.frequency and app.registers[0x33] & 0x40
            samples.append(app.frequency)
            app.registers[0x67] = 100 if asleep else 0

        def frequency_text(cpu, *_):
            if cpu.reg_read(UC_ARM_REG_R1) == 43:
                pointer = cpu.reg_read(UC_ARM_REG_R0)
                labels.append(bytes(cpu.mem_read(pointer, 12)).split(b"\0", 1)[0])

        for name, callback in (("BK4819_GetRSSI", rssi), ("UI_PrintStringSmallNormal", frequency_text)):
            start = app.symbols[name][0] & ~1
            app.cpu.hook_add(UC_HOOK_CODE, callback, begin=start, end=start)
        app.set_value("gWasFKeyPressed", 1)
        app.call("MAIN_ProcessKeys", 5, 0, 0, limit=20000000)
        assert len(set(samples)) >= 16 and labels and b"0.00000" not in labels, (samples[:4], labels)
        assert app.frequency == expected and app.call("K10_RX_IsTuned") and not app.gate, (
            asleep, expected, app.frequency, app.gate)
        assert not mutations and bytes(app.nor) == original and (0xa148, 8) not in app.reads
    print("Resident spectrum F+5: cold/wake sweeps, zero-RSSI frequency, restored VFO and unchanged stock NOR passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("nor", type=Path)
    args = parser.parse_args()
    verify(args.elf, args.nor)
