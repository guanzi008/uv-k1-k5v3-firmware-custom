#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the linked K10Pro settings, channel selection and ADC initialization."""

import argparse
from pathlib import Path
import struct

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_MCLASS, UC_MODE_THUMB
from unicorn.arm_const import (
    UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
    UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_XPSR, UC_CPU_ARM_CORTEX_M0,
)

RETURN = 0x10000000
REGISTERS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
RECORD_SIZE = 64
CHANNEL_COUNT = 999
VFO_BASE = 0x10000
ATTR_BASE = 0x11000
BOOKMARK_BASE = 0x15000
BAND_POLICY = 0x19008
INLINE_BANDS = 0x19010
BAND_GROUPS = 0x1c000
BAND_GROUP_BYTES = 272
NOR_FIXTURE_SIZE = BAND_GROUPS + 8 * BAND_GROUP_BYTES
CONFIGURE = 1
RELOAD = 2


class Resident:
    def __init__(self, firmware, nor):
        self.nor = nor
        self.reads = []
        self.failed_read = None
        self.cpu = cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M0)
        cpu.mem_map(0x08000000, 0x20000)
        cpu.mem_map(0x20000000, 0x4000)
        cpu.mem_map(RETURN, 0x1000)
        with firmware.open("rb") as stream:
            elf = ELFFile(stream)
            for segment in elf.iter_segments():
                if segment["p_type"] == "PT_LOAD" and segment["p_filesz"]:
                    cpu.mem_write(segment["p_vaddr"], segment.data())
            self.symbols = {item.name: (item["st_value"], item["st_size"])
                            for item in elf.get_section_by_name(".symtab").iter_symbols() if item["st_value"]}
        address = self.symbols["PY25Q16_ReadBuffer"][0] & ~1
        cpu.hook_add(UC_HOOK_CODE, self.read_buffer, begin=address, end=address)

    def read_buffer(self, cpu, _address, _size, _context):
        offset, destination, size = (cpu.reg_read(reg) for reg in REGISTERS[:3])
        data = b"\xff" * size if (offset, size) == self.failed_read else self.nor[offset:offset + size]
        if offset >= 0x200000 and offset + size <= 0x400000 and len(data) < size:
            data = data.ljust(size, b"\xff")  # Short fixtures omit the blank private NOR half.
        assert len(data) == size, (hex(offset), size)
        self.reads.append((offset, size))
        cpu.mem_write(destination, bytes(data))
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def call(self, name, *args, limit=500000):
        entry, _ = self.symbols[name]
        for register, value in zip(REGISTERS, (*args, 0, 0, 0, 0)):
            self.cpu.reg_write(register, value & 0xffffffff)
        self.cpu.reg_write(UC_ARM_REG_XPSR, 1 << 24)
        self.cpu.reg_write(UC_ARM_REG_LR, RETURN | 1)
        extra = args[4:]
        stack = 0x20004000 - ((len(extra) * 4 + 7) & ~7)
        if extra:
            self.cpu.mem_write(stack, struct.pack(f"<{len(extra)}I", *(value & 0xffffffff for value in extra)))
        self.cpu.reg_write(UC_ARM_REG_SP, stack)
        self.cpu.emu_start(entry | 1, RETURN, count=limit)
        assert self.cpu.reg_read(UC_ARM_REG_PC) == RETURN, name
        return self.cpu.reg_read(UC_ARM_REG_R0)

    def ignore(self, name, result=0):
        if name not in self.symbols:
            return
        address = self.symbols[name][0] & ~1

        def stub(cpu, _address, _size, _context):
            cpu.reg_write(UC_ARM_REG_R0, result() if callable(result) else result)
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

        self.cpu.hook_add(UC_HOOK_CODE, stub, begin=address, end=address)

    def value(self, name):
        address, size = self.symbols[name]
        return int.from_bytes(self.cpu.mem_read(address, size), "little")

    def set_value(self, name, value):
        address, size = self.symbols[name]
        self.cpu.mem_write(address, (value & ((1 << (size * 8)) - 1)).to_bytes(size, "little"))

    def defaults(self):
        if "SETTINGS_InitEEPROM" in self.symbols:
            self.call("SETTINGS_InitEEPROM")
        else:
            name, = (name for name in self.symbols if name.startswith("SETTINGS_LoadK10Defaults"))
            self.call(name)

    def settings(self):
        address, size = self.symbols["gEeprom"]
        return bytes(self.cpu.mem_read(address, size))

    def menu_names(self):
        address, size = self.symbols["MenuListName"]
        entries = bytes(self.cpu.mem_read(address, size))
        _, count = self.symbols["MenuListId"]
        width = size // count
        return [entries[i:i + width].split(b"\0", 1)[0].decode("gb2312")
                for i in range(0, size, width)]


def put_record(nor, address, frequency, name=b""):
    nor[address:address + RECORD_SIZE] = bytes(RECORD_SIZE)
    struct.pack_into("<I", nor, address, frequency)
    nor[address + 0x0e] = 9
    nor[address + 0x18:address + 0x18 + len(name)] = name


def enabled_bands(nor):
    if nor[BAND_POLICY] != 1:
        return set(range(7))
    selected = nor[BAND_POLICY + 1]
    address = INLINE_BANDS
    if 1 <= selected <= 8:
        headers = [struct.unpack_from("<I", nor, BAND_GROUPS + i * BAND_GROUP_BYTES)[0]
                   for i in range(selected)]
        if all(header == 0x5a5a9876 for header in headers):
            address = BAND_GROUPS + (selected - 1) * BAND_GROUP_BYTES + 16
    return {band for band, flag in enumerate(nor[address:address + 7]) if flag} or {5}


def verify(elf):
    nor = bytearray(b"\xff" * NOR_FIXTURE_SIZE)
    mr = CHANNEL_COUNT - 1
    mr_address = mr * RECORD_SIZE
    band = 5
    vfo = CHANNEL_COUNT + band
    vfo_a = VFO_BASE + 2 * band * RECORD_SIZE
    vfo_b = vfo_a + RECORD_SIZE
    put_record(nor, mr_address, 14552500, b"LAST")
    put_record(nor, vfo_a, 43322500)
    put_record(nor, vfo_b, 43317500)
    nor[ATTR_BASE + mr - 1:ATTR_BASE + mr + 1] = b"\x02\xa2"  # Prior slot has a valid attribute and erased record.
    nor[ATTR_BASE + vfo] = band
    struct.pack_into("<6H", nor, BOOKMARK_BASE, mr - 1, vfo, vfo, vfo, mr - 1, 0xffff)

    app = Resident(elf, nor)
    app.defaults()
    app.call("RADIO_ConfigureChannel", 0, RELOAD)
    app.call("RADIO_ConfigureChannel", 1, RELOAD)
    assert struct.unpack_from("<6H", app.settings()) == (mr, vfo, vfo, vfo, mr, 0)
    assert b"LAST\0" in app.settings()
    assert struct.pack("<I", 14552500) in app.settings() and struct.pack("<I", 43317500) in app.settings()
    assert (mr_address, RECORD_SIZE) in app.reads and (vfo_b, RECORD_SIZE) in app.reads
    assert app.call("RADIO_FindNextChannel", 0, 1, 0, 0) == mr
    assert app.call("RADIO_FindNextChannel", 0xffff, -1, 0, 0) == mr
    original_settings = {(0x13000, 0x30), (BOOKMARK_BASE, 16)}
    assert original_settings <= set(app.reads)
    assert all(size in (1, 2, 4, 10, 12, 13, RECORD_SIZE) or (addr, size) in original_settings
               for addr, size in app.reads), app.reads

    settings_address, _ = app.symbols["gEeprom"]
    vfo_frequency = app.settings().index(struct.pack("<I", 43317500))
    new_frequency = struct.pack("<I", 43330000)
    app.cpu.mem_write(settings_address + vfo_frequency, new_frequency)
    app.reads.clear()
    app.call("RADIO_ConfigureChannel", 1, CONFIGURE)
    assert app.settings().count(new_frequency) == 2 and not app.reads

    app.failed_read = (mr_address, RECORD_SIZE)
    app.call("RADIO_ConfigureChannel", 0, RELOAD)
    assert struct.unpack_from("<H", app.settings()) == (vfo,)
    assert (vfo_a, RECORD_SIZE) in app.reads and struct.pack("<I", 43322500) in app.settings()
    app.failed_read = None

    nor[:] = b"\xff" * len(nor)
    app.defaults()
    app.call("RADIO_ConfigureChannel", 0, RELOAD)
    app.call("RADIO_ConfigureChannel", 1, RELOAD)
    assert struct.unpack_from("<6H", app.settings()) == (1001, 1004, 1001, 1004, 0, 0)
    assert b"LAST\0" not in app.settings()
    assert app.call("RADIO_FindNextChannel", 0, 1, 0, 0) == 0xffff
    print("Resident ARM ELF: CH999, scan wrap, A/B bookmarks, RAM tuning, and failed/erased NOR fallback passed")

    # Restrict both sides to UHF, then restore the saved VHF VFOs on startup.
    nor[BAND_POLICY:BAND_POLICY + 2] = b"\1\0"
    nor[INLINE_BANDS:INLINE_BANDS + 7] = bytes(7)
    struct.pack_into("<6H", nor, BOOKMARK_BASE, 1001, 1001, 1001, 1001, 0, 0)
    app.defaults()
    app.call("RADIO_ConfigureChannel", 0, RELOAD)
    app.call("RADIO_ConfigureChannel", 1, RELOAD)
    assert struct.unpack_from("<4H", app.settings()) == (1004, 1004, 1004, 1004)
    print("Resident ARM VFO: all-disabled stock bands retain UHF and skip a disabled bookmark")

    nor[0x13008] = 0
    nor[0x1300c] = 2
    struct.pack_into("<2H", nor, BOOKMARK_BASE + 8, 7, 17)
    app.defaults()
    assert struct.unpack_from("<2H", app.settings()) == (7, 17)
    assert app.settings()[12:14] == b"\1\1"
    print("Resident ARM startup: forced-memory bookmarks and active B side passed")


def verify_adc(elf):
    app = Resident(elf, b"")
    cpu = app.cpu
    cpu.mem_map(0x40000000, 0x30000)
    cpu.mem_map(0x50000000, 0x2000)
    gpiob = 0x50000400
    adc = 0x40012400
    def finish_calibration(uc, _access, address, _size, _value, _ctx):
        control, = struct.unpack("<I", uc.mem_read(address, 4))
        if control & 4:
            uc.mem_write(address, struct.pack("<I", control & ~4))

    cpu.hook_add(UC_HOOK_MEM_READ, finish_calibration, begin=adc + 8, end=adc + 8)
    # Exercise PB2 in its normal LCD output mode and with a different initial configuration.
    for mode in (0x55555559, 0xaaaaaaa4):
        cpu.mem_write(gpiob, struct.pack("<I", mode))
        app.call("BOARD_ADC_Init")
        assert struct.unpack("<I", cpu.mem_read(gpiob, 4)) == (mode | 0xf,)
        assert struct.unpack("<I", cpu.mem_read(adc + 0x38, 4))[0] & 0x1f == 8
    print("Resident ARM ADC: PB0/PB1 analog, PB2 preserved, battery channel 8 selected")


def verify_backlight(elf, nor):
    app = Resident(elf, bytearray(nor))
    cpu = app.cpu
    cpu.mem_map(0x40000000, 0x30000)
    cpu.mem_map(0x50000000, 0x2000)
    gpioa, enable = 0x50000000, 1 << 13
    latch = False

    def lamp_gate(_cpu, _event, address, _size, value, _context):
        nonlocal latch
        if value & enable:
            latch = address == gpioa + 0x18

    for offset in (0x18, 0x28):
        cpu.hook_add(UC_HOOK_MEM_WRITE, lamp_gate, begin=gpioa + offset, end=gpioa + offset)
    for name in ("K10_GNSS_Start", "K10_GNSS_Stop", "K10_Bluetooth_Start", "K10_Bluetooth_Stop"):
        app.ignore(name)

    def pwm():
        return tuple(struct.unpack("<I", cpu.mem_read(address, 4))[0]
                     for address in (0x40012c3c, 0x40000034, 0x40000438))

    app.call("BACKLIGHT_InitHardware")
    assert struct.unpack("<I", cpu.mem_read(gpioa, 4))[0] >> 26 & 3 == 1
    assert not latch and pwm() == (0, 0, 0)
    app.defaults()
    app.set_value("gK5startup", 0)
    app.call("BACKLIGHT_TurnOn")
    factory_mode = nor[0x1300d]
    factory_pwm = tuple(25 * (value if value <= 100 else 50) for value in nor[0x13024:0x13027])
    mode = factory_mode if factory_mode <= 11 else 5
    seconds = mode if mode <= 5 else 5 * (mode - 4)
    ticks = 1 + 2 * seconds if 1 <= mode <= 10 else 0
    assert latch == bool(mode) and pwm() == (factory_pwm if mode else (0, 0, 0))
    assert app.value("gBacklightCountdown_500ms") == ticks
    for mode, ticks in ((0, 0), (1, 3), (5, 11), (6, 21), (10, 61), (11, 0), (255, 11)):
        app.call("BACKLIGHT_TurnOff")
        assert not latch and pwm() == (0, 0, 0)
        app.nor[0x1300d] = mode
        app.call("SETTINGS_LoadK10RadioSettings")
        app.call("BACKLIGHT_TurnOn")
        assert latch == bool(mode) and pwm() == (factory_pwm if mode else (0, 0, 0))
        assert app.value("gBacklightCountdown_500ms") == ticks
    app.nor[0x13024:0x13027] = bytes((10, 31, 255))
    app.call("SETTINGS_LoadK10RadioSettings")
    assert latch and pwm() == (250, 775, 1250)

    from replay_resident_cps import model_nor_writes
    from replay_resident_gnss import GPS
    model_nor_writes(app)
    expected = bytearray(app.nor[0x13000:0x14000])
    for label, level in (("红亮度", 12), ("绿亮度", 34), ("蓝亮度", 56)):
        GPS.menu(app, level, label)
    expected[0x24:0x27] = bytes((12, 34, 56))
    assert app.nor[0x13000:0x14000] == expected and pwm() == (300, 850, 1400)

    GPS.menu(app, 1, "收发灯")
    expected[0x21] = 1
    assert app.nor[0x13000:0x14000] == expected
    app.call("BACKLIGHT_K10SetActivity", 1)
    assert latch and pwm() == (0, 2500, 0)
    app.call("BACKLIGHT_TurnOff")
    assert latch and pwm() == (0, 2500, 0)
    app.call("BACKLIGHT_K10SetActivity", 2)
    assert latch and pwm() == (2500, 0, 0)
    app.call("BACKLIGHT_K10SetActivity", 0)
    assert not latch and pwm() == (0, 0, 0)
    app.call("BACKLIGHT_TurnOn")
    assert latch and pwm() == (300, 850, 1400)
    app.call("BACKLIGHT_K10SetActivity", 1)
    GPS.menu(app, 0, "收发灯")
    expected[0x21] = 0
    assert app.nor[0x13000:0x14000] == expected and pwm() == (300, 850, 1400)
    app.call("BACKLIGHT_ForceOff")
    assert not latch and pwm() == (0, 0, 0)
    print(f"Resident ARM backlight: stock {factory_mode}s, PA13 and RGB PWM {factory_pwm}; "
          "off, wake, seven timer settings and live RGB reload passed")
    print("Resident ARM backlight menu: RGB and RX/TX switch stored in stock NOR; "
          "green/red transitions, timeout ordering and normal colour restoration passed")


def verify_battery(elf, nor):
    app = Resident(elf, bytearray(nor))
    thresholds = struct.unpack_from("<6H", nor, 0x20118)
    assert 0 < thresholds[0] < thresholds[-1] <= 4095
    address, _ = app.symbols["gBatteryVoltages"]
    app.call("SETTINGS_LoadCalibration")
    for threshold in thresholds:
        for value in (threshold - 1, threshold, threshold + 1):
            app.cpu.mem_write(address, struct.pack("<4H", *([value] * 4)))
            app.call("BATTERY_GetReadings", 0)
            level = sum(value > cutoff for cutoff in thresholds)
            assert app.value("gBatteryDisplayLevel") == (7 if level == 6 else level)
            assert app.value("gBatteryVoltageAverage") == 760 * value // thresholds[3]
    app.nor[0x20118:0x20124] = b"\xff" * 12
    app.call("SETTINGS_LoadCalibration")
    app.call("BATTERY_GetReadings", 0)
    assert app.value("gBatteryVoltageAverage") == 0 and app.value("gBatteryDisplayLevel") == 2
    print(f"Resident ARM battery: six original NOR cutoffs {thresholds}, 18 adjacent readings "
          "and erased calibration passed")


def verify_main_screen(elf, nor):
    """Run the application boot and draw the home screen with modeled peripherals."""
    app = Resident(elf, nor)
    cpu = app.cpu
    cpu.mem_map(0x40000000, 0x30000)
    cpu.mem_map(0x50000000, 0x2000)
    cpu.mem_write(0x50000810, struct.pack("<I", 1 << 13))  # PTT released
    for name in ("SYSTICK_Init", "BOARD_Init", "K10_MEMORY_Recover", "VCP_Init", "BK4819_Init",
                 "K10_GNSS_Start", "K10_GNSS_Stop", "K10_Bluetooth_Start", "K10_Bluetooth_Stop",
                 "RADIO_SetupRegisters", "SYSTEM_DelayMs", "ST7565_BlitFullScreen",
                 "ST7565_BlitStatusLine", "ST7565_ContrastAndInv", "ST7565_FillScreen"):
        app.ignore(name)
    app.call("BACKLIGHT_InitHardware")

    def keypad():
        ticks = app.value("boot_counter_10ms")
        if ticks:
            app.set_value("boot_counter_10ms", ticks - 1)
        return 19  # KEY_INVALID

    def battery(uc, *_):
        uc.mem_write(uc.reg_read(UC_ARM_REG_R0), nor[0x2011e:0x20120])
        uc.mem_write(uc.reg_read(UC_ARM_REG_R1), b"\0\0")
        uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))

    def foreground(uc, *_):
        uc.reg_write(UC_ARM_REG_PC, RETURN)
        uc.emu_stop()

    app.ignore("KEYBOARD_Poll", keypad)
    for name, callback in (("BOARD_ADC_GetBatteryInfo", battery), ("APP_Update", foreground)):
        address = app.symbols[name][0] & ~1
        cpu.hook_add(UC_HOOK_CODE, callback, begin=address, end=address)
    app.call("Main", limit=4000000)
    assert app.value("gScreenToDisplay") == 0 and not app.value("gReducedService")
    assert app.value("gBatteryVoltageAverage") == 760
    app.call("UI_DisplayMain")
    assert any(cpu.mem_read(*app.symbols["gFrameBuffer"]))
    a, b = struct.unpack_from("<2H", app.settings())
    side = "AB"[app.settings()[13]]
    print(f"Resident ARM startup to LCD: A index {a}, B index {b}, active {side}, "
          "normal main screen and 7.60 V passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path, help="ELF from the K10Pro preset")
    parser.add_argument("--adc-elf", type=Path, help="Optional K10Pro ELF built with LTO disabled")
    parser.add_argument("--display-nor", type=Path, help="Original NOR for PA13, RGB and battery on --adc-elf")
    args = parser.parse_args()
    verify(args.elf)
    if args.adc_elf:
        verify_adc(args.adc_elf)
    if args.display_nor:
        if args.adc_elf is None:
            parser.error("--display-nor requires --adc-elf")
        nor = args.display_nor.read_bytes()
        verify_backlight(args.adc_elf, nor)
        verify_battery(args.adc_elf, nor)
        verify_main_screen(args.adc_elf, nor)
