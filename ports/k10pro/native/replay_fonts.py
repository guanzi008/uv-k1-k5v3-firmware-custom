#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise linked P4 font renderer with synthetic NOR fixtures.
Real owner ZK files are separately verified by resources/check_zk.py.
"""
import argparse,json
from pathlib import Path
from replay_arm import FRAME
from replay_startup_channels import PanelStartup
from unicorn.arm_const import UC_ARM_REG_R0

BASE=0x56c00
ANCHOR=0x96a22
ASCII=0x56300

class FontLab(PanelStartup):
    fail_ascii=False
    def read_nor(self,uc,address,size,context):
        start=uc.reg_read(UC_ARM_REG_R0)
        super().read_nor(uc,address,size,context)
        # A transfer may return false after partially filling the destination.
        if self.fail_ascii and ASCII<=start<ASCII+94*6:
            uc.reg_write(UC_ARM_REG_R0,0)

def main():
    p=argparse.ArgumentParser()
    p.add_argument("elf",type=Path)
    p.add_argument("--output",type=Path,required=True)
    a=p.parse_args()
    lab=FontLab(a.elf)
    lab.nor=bytearray(b"\xff"*0x200000)
    def render(data,page=1,now=0):
        lab.uc.mem_write(FRAME,bytes(1024)+b"\x5a"*16)
        lab.uc.mem_write(FRAME+2048,data+b"\0")
        lab.call("display_channel_name",FRAME,page,FRAME+2048,now)
        assert bytes(lab.uc.mem_read(FRAME+1024,16))==b"\x5a"*16
        return bytes(lab.uc.mem_read(FRAME,1024))
    profiles={
        "v6":("80f098f08080d0b0",2,12,1,0x3ffc),
        "factory":("c07c54d6547cc048",2,13,0,0x7ffe),
        "unknown":("eeeeeeeeeeeeeeee",0,16,0,0x8001),
    }
    for name,(anchor,start,width,shift,bits) in profiles.items():
        lab.nor[ANCHOR:ANCHOR+8]=bytes.fromhex(anchor)
        cols=[bits if start<=i<start+width else 0 for i in range(16)]
        g=bytes(c&255 for c in cols)+bytes(c>>8 for c in cols)
        for i in range(8):
            lab.nor[BASE+i*32:BASE+(i+1)*32]=g
        result=render(b"\xa1\xa1")
        expected=bytearray(256)
        for i,col in enumerate(cols[start:start+width]):
            expected[i]=(col>>shift)&255
            expected[128+i]=col>>(8+shift)
        assert result[128:384]==expected,name
        mixed=render(b"\xa1\xa1"*8)
        if name!="unknown":
            assert mixed[128+7*(width+1)]==expected[0]
            assert mixed==render(b"\xa1\xa1"*8,now=1350)
        else:
            # 8 x 17 columns requires whole-character scrolling.
            for i in range(8):
                lab.nor[BASE+i*32:BASE+(i+1)*32]=bytes([i+1]*32)
            seq=b"".join(bytes((0xa1,0xa1+i)) for i in range(8))
            assert render(seq)[128]==1 and render(seq,now=1350)[128]==2
            assert render(seq,now=0xffffffff)[128]==2
    question=bytes([2,1,0x51,9,6,0])
    lab.nor[ASCII+6*(ord("?")-33):ASCII+6*(ord("?")-32)]=question
    lab.nor[ASCII+6*(ord("A")-33):ASCII+6*(ord("A")-32)]=b"\x7e\x09\x09\x09\x7e\0"
    assert render(b"\xa1")==render(b"?")
    assert render(b"\xa1A")==render(b"?A")
    assert render(b"\xf8\x80")==render(b"??")
    assert not any(render(b"A",page=7))
    assert not any(render(b"A",page=8))
    render(b"\xa1",page=6)
    lab.fail_ascii=True
    lab.uc.mem_write(FRAME,bytes(1024))
    lab.uc.mem_write(FRAME+2048,b"A\0")
    # Fifth AAPCS argument lives on the emulated stack, not in r4.
    stack=0x20003ff8
    lab.uc.mem_write(stack,bytes(8))
    lab.call("display_small_ascii",FRAME,0,0,FRAME+2048,stack_top=stack)
    failed=bytes(lab.uc.mem_read(FRAME,6))
    lab.uc.mem_write(FRAME,bytes(1024))
    lab.uc.mem_write(stack,bytes(8))
    lab.call("frontpanel_draw_text_at",FRAME,0,0,FRAME+2048,stack_top=stack)
    assert failed==bytes(lab.uc.mem_read(FRAME,6))
    report={"synthetic_profiles":list(profiles),"eight_glyph_names":True,
        "unknown_scroll":True,"malformed_gb2312":True,"page_bounds":True,
        "partial_read_fallback":True,"physical_display":False}
    a.output.write_text(json.dumps(report,indent=2)+"\n")
    print(json.dumps(report))
if __name__=="__main__":main()
