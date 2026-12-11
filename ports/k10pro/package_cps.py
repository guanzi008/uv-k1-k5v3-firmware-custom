#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Package F4HWN and replay normal upgrades against the archived Chinese BL.

The stock bootloader executes in Unicorn. Flash status, transport delivery
and the peripherals referenced by the cold-start replay are modeled.
"""

import argparse
import hashlib
import json
from pathlib import Path
from runpy import run_path
import struct
import sys

from elftools.elf.elffile import ELFFile
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_PROT_ALL
from unicorn.arm_const import (
    UC_ARM_REG_LR, UC_ARM_REG_MSP, UC_ARM_REG_PC, UC_ARM_REG_R0,
    UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R6, UC_ARM_REG_XPSR,
)

PORT = Path(__file__).resolve().parent
ARCHIVE = PORT.parents[3]
sys.path[:0] = [
    str(PORT / "research/tools"),
    str(ARCHIVE / "records/BL-8.01.10"),
    str(ARCHIVE / "backup-firmware"),
]
from fwtool import container_report, pack_firmware, unpack_firmware
from replay_bootloader import APP, BUFFER, FLASH, FLASH_SIZE, RETURN, SAMPLE_SHA256, STATE, return_from_hook
from verify_bl_cold_start import FLASH_REG, GPIO_B, RCC, SCB, PeripheralModel, verify_ready
from verify_image import RESIDENT_LIMIT, VerificationError, verify_image

VERSION = "8.01.F4HWN"
SECTOR = 8192
PAGE = 256
RING_SIZE = 2048
FLASH_END = FLASH + FLASH_SIZE


class ApplicationBoot(PeripheralModel):
    def stock_entered(self, *_):
        # The installed application has its own reset entry and layout.
        pass

    def sleep_event(self, cpu, address, size, data):
        if address < APP:
            super().sleep_event(cpu, address, size, data)


def linked_symbols(elf_path, raw,
                   names=("main", "SysTick_Handler", "BOARD_PowerSenseService", "SystemCoreClock")):
    with elf_path.open("rb") as file:
        elf = ELFFile(file)
        segments = [seg for seg in elf.iter_segments() if seg["p_type"] == "PT_LOAD" and seg["p_filesz"]]
        assert len(raw) == max(seg["p_paddr"] + seg["p_filesz"] - APP for seg in segments)
        for seg in segments:
            offset = seg["p_paddr"] - APP
            data = seg.data()
            assert offset >= 0 and raw[offset:offset + len(data)] == data
        symbols = elf.get_section_by_name(".symtab")
        return {name: symbols.get_symbol_by_name(name)[0]["st_value"]
                for name in names}


def flash_replay(snapshot, package, transport, tools, entry, *, entry_label="f4hwn_main", expected_vtor=APP):
    model = ApplicationBoot(snapshot[:APP - FLASH], snapshot[APP - FLASH:])
    model.run_reset()
    verify_ready(model, tools)
    cpu = model.cpu
    buffer = BUFFER if transport == 0 else 0x20001DE0
    ring = 0x200001A0 if transport == 0 else 0x200015E0
    valid = RETURN - 4
    cursor = RING_SIZE - 3
    erases, programmed, replies = [], [], []
    cpu.mem_protect(APP, FLASH_END - APP, UC_PROT_ALL)
    cpu.mem_write(FLASH_REG + 0x10, struct.pack("<I", 1))

    def flash_write(_cpu, _access, address, size, value, _ctx):
        control = model.machine.u32(FLASH_REG + 0x14)
        assert APP <= address < FLASH_END and size == 4
        if control & (1 << 11):
            assert address % SECTOR == 0 and value == 0xffffffff
            erases.append(address)
            cpu.mem_write(address, b"\xff" * SECTOR)
        else:
            assert control & 1 and address % 4 == 0
            assert model.machine.u32(address) & value == value
            programmed.append(address)

    def respond(_cpu, _address, _size, _ctx):
        assert cpu.reg_read(UC_ARM_REG_R0) == transport
        ptr, count = cpu.reg_read(UC_ARM_REG_R1), cpu.reg_read(UC_ARM_REG_R2)
        replies.append(bytes(cpu.mem_read(ptr, count)))
        return_from_hook(cpu)

    cpu.hook_add(UC_HOOK_MEM_WRITE, flash_write, begin=FLASH, end=FLASH_END - 1)
    cpu.hook_add(UC_HOOK_CODE, respond, begin=0x080004F4, end=0x080004F4)

    def call(address, *registers, stack_argument=None):
        stack = model.machine.u32(FLASH)
        if stack_argument is not None:
            stack -= 8
            model.machine.put_u32(stack, stack_argument)
        cpu.reg_write(UC_ARM_REG_MSP, stack)
        cpu.reg_write(UC_ARM_REG_LR, RETURN | 1)
        cpu.reg_write(UC_ARM_REG_XPSR, 1 << 24)
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), registers):
            cpu.reg_write(reg, value)
        cpu.emu_start(address | 1, RETURN, count=60000)
        assert cpu.reg_read(UC_ARM_REG_PC) == RETURN
        return cpu.reg_read(UC_ARM_REG_R0)

    def decode_frame(wire):
        nonlocal cursor
        first = min(RING_SIZE - cursor, len(wire))
        cpu.mem_write(ring + cursor, wire[:first])
        if first != len(wire):
            cpu.mem_write(ring, wire[first:])
        end = (cursor + len(wire)) % RING_SIZE
        # The same ring decoder is called by the BL USB and USART1 loops.
        cursor = call(0x08000202, ring, cursor, end, buffer, stack_argument=valid)
        assert cursor == end
        return bool(cpu.mem_read(valid, 1)[0])

    def send(body):
        assert decode_frame(tools["frame"](body))
        assert bytes(cpu.mem_read(buffer, len(body))) == body
        call(0x080002F4, transport, buffer)

    connect = struct.pack("<HH16s", 0x02D8, 24, package.version.encode("ascii"))
    bad = bytearray(tools["frame"](connect))
    bad[-4] ^= 1
    assert not decode_frame(bytes(bad))
    assert bytes(cpu.mem_read(STATE + 2, 1)) == b"\0"
    assert not (erases or programmed or replies)
    for version in (b"K10F4", b"8.02.16"):
        send(struct.pack("<HH16s", 0x02D8, 24, version))
        assert bytes(cpu.mem_read(STATE + 2, 1)) == b"\0"
        assert not (erases or programmed or replies)
    send(connect)
    assert bytes(cpu.mem_read(STATE + 2, 1)) == b"\1"
    assert not (erases or programmed or replies)
    nonce = 0x12345678
    pages = (len(package.raw) + PAGE - 1) // PAGE
    padded = package.raw.ljust(pages * PAGE, b"\0")
    assert APP + len(padded) <= RESIDENT_LIMIT
    for index in range(pages):
        payload = padded[index * PAGE:(index + 1) * PAGE]
        send(struct.pack("<HHIHHHH", 0x02C1, 272, nonce, index, pages, PAGE, 0) + payload)
        ack, = replies
        assert struct.unpack_from("<HHIHB", ack) == (0x02C2, 8, nonce, index, 0)
        replies.clear()
        if index == 0:
            # Simulate a fresh boot with only the first app page programmed.
            partial = bytes(cpu.mem_read(FLASH, FLASH_SIZE))
            recovery = PeripheralModel(partial[:APP - FLASH], partial[APP - FLASH:])
            recovery.run_reset()
            verify_ready(recovery, tools)
    assert bytes(cpu.mem_read(STATE, 1)) == b"\3"
    assert erases == list(range(APP, FLASH_END, SECTOR))
    assert programmed == list(range(APP, APP + len(padded), 4))
    installed = bytes(cpu.mem_read(FLASH, FLASH_SIZE))
    assert installed[:APP - FLASH] == snapshot[:APP - FLASH]
    assert installed[APP - FLASH:] == padded.ljust(FLASH_END - APP, b"\xff")

    # Resume the stock loop at its completion-state check. Its normal
    # state-3 branch waits and executes the application handoff.
    cpu.hook_add(UC_HOOK_CODE, lambda *_: model.stop(entry_label),
                 begin=entry & ~1, end=entry & ~1)
    cpu.reg_write(UC_ARM_REG_R6, STATE)
    model.outcome = None
    model.run(0x08001274, model.machine.u32(FLASH))
    assert model.outcome == entry_label and model.machine.u32(SCB + 8) == expected_vtor
    assert cpu.reg_read(UC_ARM_REG_MSP) == struct.unpack_from("<I", package.raw)[0]
    return installed, {
        "transport": "USB" if transport == 1 else "USART1",
        "ready_frame": "0x02c0",
        "ptt_samples": model.result()["upgrade_key_samples"]["ptt_samples"],
        "acknowledged_blocks": pages,
        "bad_connect_crc_rejected": True,
        "rejected_version_families": ["K10F4", "8.02.16"],
        "actual_bl_ring_decoder": True,
        "ptt_ready_after_interrupted_first_page": True,
        "sector_erases": len(erases),
        "program_word_writes": len(programmed),
        "program_end_exclusive": f"0x{APP + len(padded):08x}",
        "completion_state": 3,
        "application_readback_matches": True,
        f"completion_branch_reached_{entry_label}": True,
        "resident_bootloader_and_identity_unchanged": True,
    }


def verify_app_and_reentry(installed, symbols, tools):
    entry, tick, service, clock = (symbols[name] for name in
                                 ("main", "SysTick_Handler", "BOARD_PowerSenseService", "SystemCoreClock"))
    model = ApplicationBoot(installed[:APP - FLASH], installed[APP - FLASH:], ptt_levels=(1,))
    model.stop_at_app = False
    cpu = model.cpu
    main_hook = cpu.hook_add(UC_HOOK_CODE, lambda *_: model.stop("f4hwn_main"),
                             begin=entry & ~1, end=entry & ~1)
    model.run_reset()
    assert model.outcome == "f4hwn_main" and model.machine.u32(SCB + 8) == APP
    assert cpu.reg_read(UC_ARM_REG_MSP) == struct.unpack_from("<I", installed, APP - FLASH)[0]
    cpu.hook_del(main_hook)
    cpu.hook_add(UC_HOOK_MEM_WRITE, lambda *_: model.stop("systick_started"), begin=0xE000E014, end=0xE000E014)
    model.outcome = None
    cpu.emu_start(cpu.reg_read(UC_ARM_REG_PC) | 1, 0, count=30000)
    assert model.outcome == "systick_started" and model.machine.u32(clock) == 48000000
    assert model.machine.u32(FLASH_REG) & 3 == 1
    assert model.machine.u32(RCC + 8) & 0x3f == 0x12
    assert model.machine.u32(GPIO_B) >> 14 & 3 == 0
    assert model.machine.u32(GPIO_B + 12) >> 14 & 3 == 2

    stack = cpu.reg_read(UC_ARM_REG_MSP)
    model.machine.call(tick & ~1, stack_pointer=stack)
    model.power_high = False
    for _ in range(6):
        model.machine.call(tick & ~1, stack_pointer=stack)
    model.machine.call(service & ~1, stack_pointer=stack)
    assert not model.reset_requests
    model.machine.call(tick & ~1, stack_pointer=stack)
    assert not model.reset_requests
    model.outcome = None
    model.run(service & ~1, stack, instruction_budget=10000)
    assert model.outcome == "system_reset_requested" and model.reset_requests == 1

    after_reset = PeripheralModel(installed[:APP - FLASH], installed[APP - FLASH:])
    after_reset.run_reset()
    verify_ready(after_reset, tools)
    return {
        "reset_reached_f4hwn_main": True,
        "vtor": f"0x{APP:08x}",
        "flash_latency": model.machine.u32(FLASH_REG) & 3,
        "system_clock_hz": model.machine.u32(clock),
        "power_off_ticks_before_foreground_reset": 7,
        "ptt_reentered_upgrade_after_reset": True,
    }


def verify_boundary(snapshot, raw, entry, tools):
    size = RESIDENT_LIMIT - APP
    maximum = raw.ljust(size, b"\xff")
    try:
        pack_firmware(maximum + b"\xff", VERSION, app_limit=RESIDENT_LIMIT)
    except VerificationError as exc:
        rejection = str(exc)
    else:
        raise AssertionError("one byte beyond the application boundary was accepted")
    package = unpack_firmware(pack_firmware(maximum, VERSION, app_limit=RESIDENT_LIMIT))
    assert package.raw == maximum
    uart_image, uart = flash_replay(snapshot, package, 0, tools, entry)
    usb_image, usb = flash_replay(snapshot, package, 1, tools, entry)
    assert uart_image == usb_image and uart_image[-PAGE:] == b"\xff" * PAGE
    return {
        "maximum_image_bytes": size,
        "one_byte_over_limit_rejected_by_packer": rejection,
        "last_application_page_left_erased": True,
        "upgrade_replay": [uart, usb],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("raw", type=Path)
    parser.add_argument("output", type=Path, nargs="?")
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--bl-sample", type=Path, default=ARCHIVE / "PY32F071C1BT6-flash.bin")
    parser.add_argument("--verify-only", action="store_true", help="execute the upgrade replay without writing a CPS file")
    parser.add_argument("--boundary", action="store_true", help="replay the last allowed page and check the one-byte overflow")
    args = parser.parse_args()
    if (args.output is None) != args.verify_only:
        parser.error("provide an output path or use --verify-only")
    if args.report.exists() or (args.output and
                               (args.report.resolve() == args.output.resolve() or args.output.exists())):
        parser.error("provide distinct, unused package and report paths")
    raw = args.raw.read_bytes()
    linked = verify_image(raw, app_limit=RESIDENT_LIMIT)
    symbols = linked_symbols(args.elf, raw)
    container = pack_firmware(raw, VERSION, app_limit=RESIDENT_LIMIT)
    package = unpack_firmware(container)
    assert package.raw == raw and package.version == VERSION
    snapshot = args.bl_sample.read_bytes()
    assert len(snapshot) == FLASH_SIZE and hashlib.sha256(snapshot).hexdigest() == SAMPLE_SHA256
    tools = run_path(str(ARCHIVE / "display-8.01.49/v6-full-fonts/k10pro-fonts.py"))
    uart_image, uart = flash_replay(snapshot, package, 0, tools, symbols["main"])
    usb_image, usb = flash_replay(snapshot, package, 1, tools, symbols["main"])
    assert uart_image == usb_image
    report = {
        "container": container_report(container, app_limit=RESIDENT_LIMIT),
        "linked_application": linked,
        "bootloader_sample_sha256": SAMPLE_SHA256,
        "roundtrip_byte_exact": True,
        "upgrade_replay": [uart, usb],
        "application_boot_and_reentry": verify_app_and_reentry(usb_image, symbols, tools),
        "physical_device_programmed": False,
    }
    if args.boundary:
        report["application_boundary"] = verify_boundary(snapshot, raw, symbols["main"], tools)
    report["cps_file_written"] = args.output is not None
    if args.output:
        with args.output.open("xb") as file:
            file.write(container)
    with args.report.open("x", encoding="utf-8") as file:
        file.write(json.dumps(report, indent=2) + "\n")
    print(f"{VERSION}: {usb['acknowledged_blocks']} blocks through USB and USART1; application boot and PTT reentry passed")


if __name__ == "__main__":
    main()
