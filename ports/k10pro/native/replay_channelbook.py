#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise ChannelBook through the linked K10 main loop and board model."""
import argparse
import json
from pathlib import Path

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R1, UC_ARM_REG_R2

from replay_arm import APP_BASE
from replay_panel import PanelModel, VFO_A, LAST
from replay_power_switch import PowerCycle
from replay_startup_channels import PanelStartup

MODE = 11
DMA_CCR1 = 0x40020008
TIM15_CR1 = 0x40014000
NAME = bytes.fromhex("a1a1a1a2a1a3a1a4a1a5a1a6a1a7a1a8")


class BookPanel(PanelModel):
    def __init__(self, elf, features, *, ptt=False):
        super().__init__(elf, False, set(features))
        self.ptt_test = ptt
        self.names = []
        self.nor_before = bytes(self.nor)
        address = self.symbol['display_channel_name'] & ~1
        self.uc.hook_add(UC_HOOK_CODE, self.observe_name, begin=address, end=address)

    def observe_name(self, uc, _address, _size, _context):
        if self.uc.mem_read(self.symbol['mode'], 1)[0] != MODE:
            return
        page = uc.reg_read(UC_ARM_REG_R1)
        assert page in (2, 5), page
        pointer = uc.reg_read(UC_ARM_REG_R2)
        self.names.append(bytes(uc.mem_read(pointer, 17)).split(b'\0', 1)[0])

    def keypad(self):
        result = super().keypad()
        if self.ptt_test and self.ms in (64, 72):
            pointer = self.uc.reg_read(UC_ARM_REG_R1)
            self.uc.mem_write(pointer + 3, b'\x04' if self.ms == 64 else b'\x00')
        return result

    def idle(self):
        if self.uc.mem_read(self.symbol['mode'], 1)[0] == MODE:
            assert self.freq == VFO_A, 'Browsing changed the receiver frequency'
            assert not self.read32(TIM15_CR1) & 1
            assert not self.read32(DMA_CCR1) & 1
        return super().idle()

    def check(self):
        self.filters = {}
        self.gnss_states = {}
        self.keys = {8: (17, False), 16: (14, False)}
        self.expected = {0: (VFO_A, 0x6142, False), 24: (VFO_A, 0x6142, False)}
        self.feature_states = {8: (0, True), 16: (MODE, False)}
        if self.ptt_test:
            self.keys.update({64: (255, True), 72: (255, True), 80: (255, True)})
            self.feature_states.update({56: (MODE, False), 64: (0, False), 72: (0, False), 80: (0, False)})
            self.expected.update({64: (VFO_A, 0x6142, False), 80: (VFO_A, 0x6142, False)})
            self.end = 96
        else:
            # Bounded indexing remains responsive over ordinary main-loop
            # ticks. Enter CH999, locate it, then explicitly confirm selection.
            self.keys.update({1600: (17, False), 1624: (9, False), 1632: (9, False),
                              1640: (9, False), 1656: (17, False), 1760: (17, False)})
            self.feature_states.update({1592: (MODE, False), 1664: (MODE, False), 1760: (0, False)})
            self.expected.update({1664: (VFO_A, 0x6142, False), 1760: (LAST, 0x6142, False)})
            self.end = 1776
        self.uc.emu_start(self.read32(APP_BASE + 4), 0, timeout=20000000, count=50000000)
        assert self.finished
        assert bytes(self.nor) == self.nor_before, 'Browsing changed NOR'
        assert all(value == 0x22 for reg, value in self.rf_writes if reg == 0x36)
        assert all(not value & 0x20 for reg, value in self.rf_writes if reg == 0x33)
        if not self.ptt_test:
            assert NAME in self.names, 'Eight-GB2312-character name was not rendered'
            state = PanelStartup.state(self)
            assert state['sides'][0] == 999 and state['active'] == 'A', state
        return {
            'menu_star_entry': True,
            'unchanged_frequency_while_browsing': True,
            'no_adc_capture': True,
            'nor_unchanged': True,
            **({'ptt_exits_during_indexing': True, 'held_ptt_no_tx': True} if self.ptt_test else
               {'direct_ch999_selection': True, 'full_eight_glyph_name': True, 'existing_panel_activate': True}),
        }


def power_during_indexing(elf, features):
    lab = PowerCycle(elf, set(features))
    lab.foreground(lab.read32(APP_BASE + 4))
    assert not lab.sample([1])
    context = lab.uc.context_save()
    lab.call('panel_key', 17, 10)
    lab.call('panel_key', 14, 20)
    assert lab.call('receiver_current') == MODE
    lab.call('receiver_poll', 30)
    lab.uc.context_restore(context)
    assert lab.sample([0] * 7 + [1])
    assert not lab.reset_requests
    lab.foreground(lab.uc.reg_read(UC_ARM_REG_PC))
    assert lab.reset_requests == [0x05FA0004]
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('elf', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--features', nargs='+', required=True)
    args = parser.parse_args()
    report = {
        'scope': 'Linked Thumb main loop with modeled peripherals; not physical hardware',
        'selection': BookPanel(args.elf, args.features).check(),
        'ptt': BookPanel(args.elf, args.features, ptt=True).check(),
        'pb7_reset_during_indexing': power_during_indexing(args.elf, args.features),
        'physical_display': False,
    }
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report))


if __name__ == '__main__':
    main()
