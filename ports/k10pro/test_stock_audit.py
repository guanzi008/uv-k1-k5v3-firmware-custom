#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import struct
import unittest
from stock_audit import BASE, bl_target, resolve

def words(*v):
    return struct.pack("<"+"H"*len(v),*v)
def encode_bl(off,target):
    d=(target-(BASE+off+4))&0x1ffffff
    s=d>>24
    j1=1^((d>>23)&1)^s
    j2=1^((d>>22)&1)^s
    return words(0xf000|(s<<10)|((d>>12)&0x3ff),
                 0xd000|(j1<<13)|(j2<<11)|((d>>1)&0x7ff))
class Audit(unittest.TestCase):
    def test_bl(self):
        for off in (0,2,100):
            for target in (BASE+0x1234,BASE-0x100,BASE+0x1ff00):
                self.assertEqual(bl_target(bytes(off)+encode_bl(off,target),off),target)
        self.assertIsNone(bl_target(words(0xf000,0x8000),0))
    def test_constants(self):
        raw=words(0x2038,0x2112,0x0109,0x3104)
        self.assertEqual(resolve(raw,len(raw),0),0x38)
        self.assertEqual(resolve(raw,len(raw),1),0x124)
        self.assertIsNone(resolve(raw,len(raw),2))
        self.assertEqual(resolve(words(0x2050,0x4601),4,1),0x50)
        self.assertIsNone(resolve(words(0x2038,0xe000),4,0))
    def test_literal(self):
        self.assertEqual(resolve(words(0x4900,0x2038)+struct.pack("<I",0x12345678),4,1),0x12345678)
if __name__=="__main__":
    unittest.main()
