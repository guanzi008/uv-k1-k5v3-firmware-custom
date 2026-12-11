#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run packets emitted by the browser JS through the original K10 Pro BL."""

import argparse
import hashlib
import json
from pathlib import Path
from runpy import run_path
import struct
import subprocess

from package_cps import (
    APP, ARCHIVE, FLASH, SAMPLE_SHA256, ApplicationBoot, flash_replay,
    unpack_firmware, verify_ready,
)


def verify(cps, sample):
    snapshot = sample.read_bytes()
    assert hashlib.sha256(snapshot).hexdigest() == SAMPLE_SHA256
    package = unpack_firmware(cps.read_bytes())
    tools = run_path(str(ARCHIVE / 'display-8.01.49/v6-full-fonts/k10pro-fonts.py'))
    model = ApplicationBoot(snapshot[:APP - FLASH], snapshot[APP - FLASH:])
    model.run_reset()
    verify_ready(model, tools)
    trace = subprocess.check_output([
        'node', '--experimental-default-type=module',
        str(Path(__file__).with_suffix('.mjs')), str(cps),
    ], input=bytes(model.uart_data[12:]).hex(), text=True)
    connect, *pages = (bytes.fromhex(packet) for packet in json.loads(trace))
    next_page = iter(pages)
    reference_frame = tools['frame']
    connection = struct.pack('<HH16s', 0x02d8, 24, package.version.encode('ascii'))

    def browser_frame(body):
        if body == connection:
            return connect
        if body[:2] == b'\xc1\x02':
            return next(next_page)
        return reference_frame(body)

    entry, = struct.unpack_from('<I', package.raw, 4)
    _, report = flash_replay(snapshot, package, 1, dict(tools, frame=browser_frame), entry,
                             entry_label='application_reset_vector', expected_vtor=FLASH)
    assert next(next_page, None) is None
    assert report['acknowledged_blocks'] == len(pages)
    assert report['resident_bootloader_and_identity_unchanged']
    print(f"Web Serial: {len(pages)} browser frames accepted by the original USB BL, application readback and entry verified")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cps', type=Path)
    parser.add_argument('--bl-sample', type=Path, default=ARCHIVE / 'PY32F071C1BT6-flash.bin')
    args = parser.parse_args()
    verify(args.cps, args.bl_sample)
