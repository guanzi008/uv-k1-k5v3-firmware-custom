#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay both broadcast chips in one linked firmware, including stop faults.

BK1080 executes its actual GPIO driver against the existing register bus model.
Si4732 executes its command driver against packet-boundary response models.
The receiver, panel, scan and PB7 foreground code execute linked Thumb code.
This does not model RF, analog routing, or an actual bootloader.
"""
import argparse
import json
from pathlib import Path

from elftools.elf.elffile import ELFFile
from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2

from replay_arm import APP_BASE, FRAME
from replay_bk1080 import Bus
from replay_fm_priority import codeplug
from replay_power_switch import PowerCycle


class BroadcastBus(Bus):
    def __init__(self, lab):
        self.lab = lab
        self.powered = False
        super().__init__(lab.uc)

    def output(self, uc, access, address, size, value, context):
        count = len(self.packets)
        super().output(uc, access, address, size, value, context)
        if len(self.packets) == count:
            return
        packet = self.packets[-1]
        if len(packet) != 4 or packet[1] != 4 or self.reject_data:
            return
        control = packet[2] * 256 + packet[3]
        self.powered = not bool(control & 0x40)
        self.lab.events.append(("bk-power", self.powered))
        assert not (self.powered and self.lab.si_powered), "Both analog sources powered"
        if self.powered:
            assert not self.lab.gate(), "BK source enabled before muting the speaker"


class Combined(PowerCycle):
    # Retain the linked chip drivers instead of PanelModel's simple tune stubs.
    def replace(self, name, action):
        if name in {"si4732_init", "si4732_fm_tune", "si4732_fm_rssi", "si4732_power_down",
                    "si4732_sync_power_down",
                    "bk1080_probe", "bk1080_tune", "bk1080_power_down"}:
            return
        super().replace(name, action)

    def __init__(self, elf, features):
        self.events = []
        self.commands = []
        self.si_powered = False
        self.si_frequency = None
        self.si_last = None
        self.si_fault = None
        self.si_present = True
        self.si_uncertain_power_up = False
        super().__init__(elf, set(features))
        self.si_error = None
        with elf.open("rb") as source:
            unit = ""
            for symbol in ELFFile(source).get_section_by_name(".symtab").iter_symbols():
                if symbol["st_info"]["type"] == "STT_FILE":
                    unit = symbol.name
                if unit == "si4732.c" and symbol.name == "last_error":
                    self.si_error = (symbol["st_value"], symbol["st_size"])
        self.bus = BroadcastBus(self)
        data = codeplug(0)  # Broadcast watches calls; PTT uses the normal interlock.
        self.nor[:len(data)] = data
        for name, action in (("write_packet", self.si_write), ("read_packet", self.si_read)):
            if name in self.symbol:
                entry = self.symbol[name] & ~1
                self.uc.hook_add(UC_HOOK_CODE, action, begin=entry, end=entry)
        # GPIO-model BK startup includes real 250/60 ms delay calls. Time passage
        # is modeled, while those pure busy loops are skipped as in its replay.
        entry = self.symbol["hal_delay_ms"] & ~1
        self.uc.hook_add(UC_HOOK_CODE, self.skip_delay, begin=entry, end=entry)
        self.foreground(self.read32(APP_BASE + 4))
        self.resume = self.uc.context_save()
        self.initial_frequency = self.freq
        self.nor_before = bytes(self.nor)

    def si_nack(self):
        # The skipped packet transport normally sets its SI4732_NACK enum.
        # Identify that private field from its real compilation unit, not a
        # guessed address or another driver's equally named last_error.
        assert self.si_error is not None
        address, size = self.si_error
        assert size in (1, 2, 4)
        self.uc.mem_write(address, (5).to_bytes(size, "little"))

    def si_write(self, uc, *_):
        packet = bytes(uc.mem_read(uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1)))
        self.commands.append(packet)
        self.si_last = packet[0]
        ok = self.si_present and self.si_last != self.si_fault
        uncertain = self.si_present and self.si_uncertain_power_up and self.si_last == 0x01
        if uncertain:
            # Command accepted by the device, but transport completion failed.
            # Subsequent shutdown also fails until the injected fault clears.
            ok = False
            self.si_fault = 0x11
        if not ok:
            self.si_nack()
        if ok or uncertain:
            if self.si_last in (0x01, 0x11):
                self.si_powered = self.si_last == 0x01
                self.events.append(("si-power", self.si_powered))
                assert not (self.si_powered and self.bus.powered), "Both analog sources powered"
                if self.si_powered:
                    assert not self.gate(), "Si source enabled before muting the speaker"
            if self.si_last in (0x20, 0x40):
                self.si_frequency = int.from_bytes(packet[2:4], "big")
        uc.reg_write(UC_ARM_REG_R0, int(ok))
        self.skip_delay(uc, 0, 0, None)

    def si_read(self, uc, *_):
        size = uc.reg_read(UC_ARM_REG_R1)
        data = bytearray(size)
        data[0] = 0x81  # CTS and STC
        if size >= 4 and self.si_last == 0x10:
            data[1] = 0x20  # Si4732 part identity
        if size >= 4 and self.si_last in (0x22, 0x42):
            data[2:4] = int(self.si_frequency or 0).to_bytes(2, "big")
        if size >= 5 and self.si_last == 0x23:
            data[4] = 42  # FM RSQ RSSI
        uc.mem_write(uc.reg_read(UC_ARM_REG_R0), bytes(data))
        if not self.si_present:
            self.si_nack()
        uc.reg_write(UC_ARM_REG_R0, int(self.si_present))
        self.skip_delay(uc, 0, 0, None)

    def press(self, *keys):
        for key in keys:
            self.call("panel_key", key, 100)

    def mode(self):
        return self.call("receiver_current")

    def gate(self):
        return bool(self.uc.mem_read(self.symbol["audio_gate"], 1)[0])

    def screen(self):
        rows = []

        def record(uc, *_):
            pointer = uc.reg_read(UC_ARM_REG_R2)
            rows.append(bytes(uc.mem_read(pointer, 32)).split(b"\0")[0].decode("ascii"))

        entry = self.symbol["frontpanel_draw_text"] & ~1
        hook = self.uc.hook_add(UC_HOOK_CODE, record, begin=entry, end=entry)
        try:
            self.call("panel_draw", FRAME, 1000)
        finally:
            self.uc.hook_del(hook)
        return rows

    def no_tx(self):
        assert not self.uc.mem_read(self.symbol["transmitting"], 1)[0]
        assert not self.rf_register.get(0x33, 0) & 0x20
        assert all(value in (0, 0x22) for reg, value in self.rf_writes if reg == 0x36)

    def ptt_exit(self):
        self.call("panel_ptt_input", 1, 4, 1000)
        self.call("panel_ptt_input", 1, 0, 1010)
        self.call("panel_ptt_input", 1, 0, 1020)
        assert self.mode() == 0
        assert not self.si_powered and not self.bus.powered
        assert self.freq == self.initial_frequency
        self.no_tx()

    def power_off(self, *, allow_stop_failure=False):
        # Return CPU state to the paused linked foreground; device/RAM state
        # established by the menu/receiver calls remains live.
        self.uc.context_restore(self.resume)
        assert not self.sample([1])
        assert self.sample([0] * 7 + [1])
        self.foreground(self.uc.reg_read(UC_ARM_REG_PC))
        assert self.reset_requests == [0x05FA0004]
        if not allow_stop_failure:
            assert not self.si_powered and not self.bus.powered
        assert not self.gate()
        self.no_tx()


def transitions(elf, features):
    lab = Combined(elf, features)
    lab.press(17, 5)
    assert lab.mode() == 5 and lab.si_powered and not lab.bus.powered
    assert lab.si_frequency == 8750
    lab.press(1)
    assert lab.mode() == 8 and lab.bus.powered and not lab.si_powered
    assert lab.bus.frequency == 9650 and lab.gate()
    # A BK seek must neither send Si seek commands nor access a Si busy field.
    before = len(lab.commands)
    lab.press(3)
    for now in (500, 700, 900):
        lab.call("receiver_poll", now)
    assert len(lab.commands) == before, "BK scan sent Si commands"
    assert lab.bus.frequency > 9650
    lab.press(18, 18)  # First cancels scan, second closes ordinary FM.
    assert lab.mode() == 0 and not lab.bus.powered and not lab.si_powered
    lab.press(17, 5, 3)
    assert lab.mode() == 6 and lab.si_frequency == 999
    assert lab.si_powered and not lab.bus.powered and lab.gate()
    lab.press(4)
    assert lab.si_frequency == 6000 and lab.gate()
    lab.press(1, 1)
    assert lab.mode() == 8 and lab.bus.powered and not lab.si_powered
    lab.press(15)  # Ordinary FM returns to Si spectrum with #.
    assert lab.mode() == 5 and lab.si_powered and not lab.bus.powered
    lab.press(1)
    assert lab.mode() == 8 and lab.bus.powered and not lab.si_powered
    lab.ptt_exit()
    assert bytes(lab.nor) == lab.nor_before
    return {"menu_si_spectrum": True, "bk_fm_and_seek": True,
            "si_mw_sw": True, "return_to_bk_fm": True,
            "single_powered_broadcast_source": True, "ptt_exit_no_tx_on_hold": True,
            "nor_unchanged": True, "power_events": lab.events}


def stop_faults(elf, features):
    bk = Combined(elf, features)
    bk.press(17, 5, 1)
    assert bk.mode() == 8 and bk.bus.powered
    bk.bus.reject_data = True
    before = len(bk.commands)
    result = bk.call("receiver_start", 5, 87500000, 200000, 1000)
    assert result != 0 and len(bk.commands) == before and not bk.si_powered
    bk.bus.reject_data = False
    result = bk.call("receiver_start", 5, 87500000, 200000, 1010)
    assert result == 0 and bk.si_powered and not bk.bus.powered

    si = Combined(elf, features)
    si.press(17, 5, 3)
    si.si_fault = 0x11
    before = len(si.bus.packets)
    result = si.call("receiver_start", 8, 0, 0, 1000)
    assert result != 0 and len(si.bus.packets) == before and not si.bus.powered
    si.si_fault = None
    result = si.call("receiver_start", 8, 0, 0, 1010)
    assert result == 0 and si.bus.powered and not si.si_powered
    return {"failed_bk_stop_blocks_si_start": True,
            "failed_si_stop_blocks_bk_start": True, "retry_recovers": True}


def shortcut_faults(elf, features):
    si = Combined(elf, features)
    si.press(17, 5)
    si.si_fault = 0x11
    si.press(1)
    assert si.mode() == 0 and not si.gate() and not si.bus.powered
    si.si_fault = None
    si.press(17, 5, 1)
    assert si.mode() == 8 and si.bus.powered and not si.si_powered

    bk = Combined(elf, features)
    bk.press(17, 5, 1)
    bk.bus.reject_data = True
    bk.press(15)
    assert bk.mode() == 0 and not bk.gate() and not bk.si_powered
    bk.bus.reject_data = False
    bk.press(17, 5)
    assert bk.mode() == 5 and bk.si_powered and not bk.bus.powered
    return {"failed_shortcuts_do_not_create_fake_fm_page": True,
            "menu_reentry_recovers_after_stop_fault": True}


def uncertain_power_up(elf, features):
    lab = Combined(elf, features)
    lab.si_uncertain_power_up = True
    result = lab.call("receiver_start", 5, 87500000, 200000, 1000)
    assert result != 0 and lab.si_powered and not lab.bus.powered
    assert not lab.gate()
    result = lab.call("receiver_start", 8, 0, 0, 1010)
    assert result != 0 and not lab.bus.powered
    lab.si_uncertain_power_up, lab.si_fault = False, None
    result = lab.call("receiver_start", 8, 0, 0, 1020)
    assert result == 0 and lab.bus.powered and not lab.si_powered
    return {"unconfirmed_power_up_requires_confirmed_shutdown": True,
            "failed_shutdown_blocks_peer_start": True, "retry_recovers": True}


def unknown_sync_failure(elf, features):
    for failed_chip in ("bk", "si"):
        for target in (5, 8):
            lab = Combined(elf, features)
            # A bus NACK is not proof that the external analog source is off.
            # Model a retained source whose transport is temporarily unavailable.
            if failed_chip == "bk":
                lab.bus.present, lab.bus.powered = False, True
            else:
                lab.si_present, lab.si_powered = False, True
            args = (target, 87500000 if target == 5 else 0, 200000 if target == 5 else 0)
            result = lab.call("receiver_start", *args, 1000)
            assert result != 0 and not lab.gate()
            assert not any(on for _, on in lab.events), "Started a source with unresolved peer state"
            lab.bus.present = lab.si_present = True
            result = lab.call("receiver_start", *args, 1010)
            assert result == 0
            assert lab.si_powered == (target == 5)
            assert lab.bus.powered == (target == 8)
    return {"unknown_peer_state_blocks_power_up": True,
            "bk_and_si_nack_fail_closed": True, "retry_recovers": True}


def warm_reset_residue(elf, features):
    for target in (5, 8):
        lab = Combined(elf, features)
        # Peripheral state survives a CPU reset; C/BSS state has already reset.
        lab.si_powered = lab.bus.powered = True
        result = lab.call("receiver_start", target, 87500000 if target == 5 else 0,
                          200000 if target == 5 else 0, 1000)
        assert result == 0
        assert lab.si_powered == (target == 5)
        assert lab.bus.powered == (target == 8)
        assert ("si-power", False) in lab.events and ("bk-power", False) in lab.events
    return {"retained_peripherals_quiesced_before_si": True,
            "retained_peripherals_quiesced_before_bk": True}


def exits(elf, features):
    for band in (5, 6):
        lab = Combined(elf, features)
        lab.press(17, 5, band)
        assert lab.mode() == 6 and not lab.gate()
        before = len(lab.commands)
        lab.call("receiver_poll", 1000)
        assert not any(c[0] in (0x15, 0x16) for c in lab.commands[before:])
        lab.ptt_exit()
    power = {}
    for name, keys in (("bk_fm", (17, 5, 1)), ("si_am", (17, 5, 3)),
                       ("si_ssb_resource_check", (17, 5, 5))):
        lab = Combined(elf, features)
        lab.press(*keys)
        assert lab.mode() in (6, 8)
        lab.power_off()
        power[name] = True
    for chip, keys in (("bk", (17, 5, 1)), ("si", (17, 5, 3))):
        lab = Combined(elf, features)
        lab.press(*keys)
        if chip == "bk":
            lab.bus.reject_data = True
        else:
            lab.si_fault = 0x11
        lab.power_off(allow_stop_failure=True)
    return {"lsb_usb_resource_check_ptt_exit": True,
            "pb7_foreground_reset": power,
            "pb7_resets_despite_chip_stop_fault": True,
            "real_ssb_patch_and_rf_audio": False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--features", nargs="+", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    features = set(args.features)
    assert {"SI4732", "BK1080"} <= features, "This replay requires both linked chips"
    report = {
        "scope": "Same linked Thumb firmware; BK GPIO bus and Si packet models; no physical hardware",
        "transitions": transitions(args.elf, features),
        "stop_faults": stop_faults(args.elf, features),
        "shortcut_faults": shortcut_faults(args.elf, features),
        "uncertain_power_up": uncertain_power_up(args.elf, features),
        "unknown_sync_failure": unknown_sync_failure(args.elf, features),
        "warm_reset_residue": warm_reset_residue(args.elf, features),
        "exits": exits(args.elf, features),
        "physical_bootloader_entry": False,
    }
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
