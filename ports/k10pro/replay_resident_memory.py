#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise panel channel save, rename and delete with the same NOR as CPS."""

import argparse
from pathlib import Path
import struct

from replay_resident_cps import model_nor_writes
from replay_resident_gnss import GPS


def verify(elf):
    app = GPS(elf)
    mutations = model_nor_writes(app)
    number = 998
    begin = number * 64
    app.nor[begin + 0x38] = 0xa5
    app.menu(number, b"ChSave")
    assert mutations and struct.unpack_from("<I", app.nor, begin)[0] == 14552500
    assert app.nor[begin + 0x17] == 4 and app.nor[begin + 0x38] == 0xa5
    assert app.nor[0x11000 + number] == 2
    assert struct.unpack_from("<H", app.settings())[0] == number

    name = 0x20003600
    app.cpu.mem_write(name, b"CH999 TEST\0")
    app.call("SETTINGS_SaveChannelName", number, name, limit=5000000)
    assert app.nor[begin + 0x18:begin + 0x22] == b"CH999 TEST"
    assert app.nor[begin + 0x38] == 0xa5
    previous = bytes(app.nor[begin:begin + 64])
    app.menu(number, b"ChDele")
    assert app.nor[0x11000 + number] == 255 and app.nor[begin:begin + 64] == previous

    app.nor[0x18000] = 0
    count = len(mutations)
    app.menu(997, b"ChSave")
    assert len(mutations) == count and app.nor[0x11000 + 997] == 255
    print("Resident ARM panel memory: CH999 save, rename, logical delete and protection passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    verify(parser.parse_args().elf)
