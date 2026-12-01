#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Hash-pinned, offline analysis of direct Thumb BL callsites in K10 8.02.16.
No execution of vendor code, no firmware distribution. Literal/constant
results are local straight-line candidates, not a recovered full call graph.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent / "research" / "tools"))
from fwtool import unpack_firmware

BASE = 0x08002000
PACK_SHA = "aa33d01a06c5f013ef46afb6c6a37dd16b15318d0e6409bbadfaba53bdb5ad5b"
RAW_SHA = "061759672cc69a1b00420ce6fae67b0756d3db111f8fa4329cadc940dcd17f17"
TARGETS = {
    0x08018944: "rf_write", 0x08018248: "rf_read",
    0x08018480: "rf_pair38_39", 0x08017FC4: "rf_gpio_mask",
    0x080174AC: "adc_channel9_site", 0x08017590: "adc_timer_init",
    0x08019C34: "si4732_probe", 0x08019AF4: "si47_patch",
    0x080191F8: "receiver_serial_a", 0x0801927C: "receiver_serial_b",
}
def u16(raw, off):
    return struct.unpack_from("<H", raw, off)[0]

def bl_target(raw, off):
    a, b = u16(raw, off), u16(raw, off+2)
    if a & 0xf800 != 0xf000 or b & 0xd000 != 0xd000:
        return None
    s = (a >> 10) & 1
    i1 = 1 ^ ((b >> 13) & 1) ^ s
    i2 = 1 ^ ((b >> 11) & 1) ^ s
    delta = (s << 24) | (i1 << 23) | (i2 << 22) | ((a & 0x3ff) << 12) | ((b & 0x7ff) << 1)
    if s:
        delta -= 1 << 25
    return BASE + off + 4 + delta

def resolve(raw, off, reg, limit=12):
    """Conservative backwards interpreter of an immediately preceding
    16-bit suffix. Unknown instruction, branch, call, store/load register,
    or ambiguous Thumb-2 boundary stops resolution. No CFG assumptions."""
    operations = []
    pos = off
    value = None
    while limit and pos >= 2:
        pos -= 2
        limit -= 1
        h = u16(raw, pos)
        # Avoid crossing an adjacent wide prefix. Conservative false negatives.
        if pos >= 2 and (u16(raw, pos-2) & 0xf800) in (0xe800, 0xf000, 0xf800):
            break
        if h & 0xf800 == 0x2000:  # MOVS immediate
            rd = (h >> 8) & 7
            if rd == reg:
                value = h & 255
                break
        elif h & 0xf800 == 0x4800:  # LDR literal
            rd = (h >> 8) & 7
            if rd == reg:
                literal = ((BASE+pos+4)&~3) + (h&255)*4 - BASE
                if literal < 0 or literal+4 > len(raw):
                    break
                value = struct.unpack_from("<I", raw, literal)[0]
                break
        elif h & 0xf800 == 0:  # LSLS immediate (including MOVS alias)
            rd, rm, shift = h&7, (h>>3)&7, (h>>6)&31
            if rd == reg:
                operations.append(("shift", shift))
                reg = rm
        elif h & 0xf800 in (0x3000, 0x3800):  # ADDS/SUBS immediate
            rd = (h>>8)&7
            if rd == reg:
                operations.append(("add", (h&255) * (-1 if h&0x800 else 1)))
        elif h & 0xff00 == 0x4600:  # MOV (register)
            rd = (h&7) | ((h>>4)&8)
            if rd == reg:
                reg = (h>>3)&15
        else:
            break
    if value is None:
        return None
    for op, val in reversed(operations):
        value = ((value << val) if op == "shift" else (value + val)) & 0xffffffff
    return value

def audit(raw):
    digest = hashlib.sha256(raw).hexdigest()
    if digest != RAW_SHA or len(raw) != 118956:
        raise ValueError("unexpected decoded reference")
    refs = {name: [] for name in TARGETS.values()}
    for off in range(192, len(raw)-3, 2):
        target = bl_target(raw, off)
        if target not in TARGETS:
            continue
        name = TARGETS[target]
        row = {"site": hex(BASE+off), "r0": resolve(raw, off, 0)}
        if name in ("rf_write", "rf_gpio_mask"):
            row["r1"] = resolve(raw, off, 1)
        refs[name].append(row)
    # A dense register-write window is a *candidate* for later function
    # entry and control-flow analysis. No claim that it is boot init.
    writes = refs["rf_write"]
    groups = []
    for row in writes:
        if not groups or int(row["site"], 16)-int(groups[-1][-1]["site"], 16)>0x50:
            groups.append([])
        groups[-1].append(row)
    dense = sorted(groups, key=len, reverse=True)[:8]
    return {
        "raw_sha256": digest, "size": len(raw),
        "scope": "direct BL-shaped words including possible data; conservative local constants only",
        "counts": {k:len(v) for k,v in refs.items()},
        "frequency_pair_calls": refs["rf_pair38_39"],
        "gpio_mask_calls": refs["rf_gpio_mask"],
        "read_constants": [r for r in refs["rf_read"] if r["r0"] is not None],
        "dense_write_candidates": dense,
        "receiver_and_adc_calls": {k:v for k,v in refs.items() if k not in
            ("rf_write","rf_read","rf_pair38_39","rf_gpio_mask")},
        "all_call_candidates": refs,
    }

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("container",type=Path)
    p.add_argument("--output",required=True,type=Path)
    args=p.parse_args()
    data=args.container.read_bytes()
    if len(data)!=118974 or hashlib.sha256(data).hexdigest()!=PACK_SHA:
        raise SystemExit("reference container length/SHA-256 mismatch")
    report=audit(unpack_firmware(data).raw)
    args.output.write_text(json.dumps(report,indent=2)+"\n")
    # Print compact evidence, not the firmware bytes or whole disassembly.
    print(json.dumps({k:v for k,v in report.items() if k!="all_call_candidates"},indent=2))

if __name__=="__main__":
    main()
