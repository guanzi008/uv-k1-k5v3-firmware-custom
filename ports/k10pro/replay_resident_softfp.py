#!/usr/bin/env python3
"""Check the linked Cortex-M0+ soft-float calls against IEEE binary64."""

import argparse
import itertools
import math
import operator
from pathlib import Path
import random
import struct

from unicorn.arm_const import UC_ARM_REG_R1

from replay_resident import Resident

SIGN = 1 << 63
INF = 0x7ff0000000000000
FRAC = (1 << 52) - 1


def divide(a, b):
    if b:
        return a / b
    if not a or math.isnan(a):
        return math.nan
    return math.copysign(math.inf, math.copysign(1.0, a) * math.copysign(1.0, b))


def verify(elf):
    core = Resident(elf, b"")
    edges = (0, 1, FRAC, FRAC + 1, INF - 1, INF, INF + 1, INF | (1 << 51))
    signed = [value | sign for value in edges for sign in (0, SIGN)]
    rng = random.Random(4829)
    pairs = list(itertools.product(signed, repeat=2))
    pairs.extend((rng.getrandbits(64), rng.getrandbits(64)) for _ in range(2048))

    for suffix, operation in (("add", operator.add), ("sub", operator.sub),
                              ("mul", operator.mul), ("div", divide)):
        name = "__aeabi_d" + suffix
        for left, right in pairs:
            a, b = struct.unpack("<dd", struct.pack("<QQ", left, right))
            expected = operation(a, b)
            value = core.call(name, left & 0xffffffff, left >> 32, right & 0xffffffff, right >> 32)
            value |= core.cpu.reg_read(UC_ARM_REG_R1) << 32
            if math.isnan(expected):
                assert (value & INF) == INF and value & FRAC, (name, left, right, value)
            else:
                word, = struct.unpack("<Q", struct.pack("<d", expected))
                assert word == value, (name, left, right, word, value)
    print(f"Resident soft-float: {4 * len(pairs)} binary64 cases, subnormals, signed zeros, NaNs and rounding passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
