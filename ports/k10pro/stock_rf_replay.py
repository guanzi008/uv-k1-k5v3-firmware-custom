#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bounded original-instruction replay of candidate RF helper functions.
This models register transactions only, never runs a radio or vendor bootloader.
Every RF read, write and delay is intercepted. Other MMIO remains unmapped.
"""
import argparse
import json
from pathlib import Path
import sys
from stock_audit import BASE, PACK_SHA, RAW_SHA, bl_target, u16
import hashlib
from fwtool import unpack_firmware
from emulate_stock import StockEmulator, EmulationError
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_MCLASS

RF_R, RF_W, RF_PAIR = 0x08018248, 0x08018944, 0x08018480
MASK = 0x08017FC4
READ_SITES = [(0x08017f8e,0x67),(0x08017fa2,0x67),(0x08017fae,0x65),(0x08017fba,0x63)]
INIT_SITES = [0x08017ff2,0x080187de,0x080186fc,0x08017b16]
VECTORS = [0,1,0x7f,0xff,0x1ff,0x200,0xa55a,0xffff]

def decode(raw, begin, end):
    md=Cs(CS_ARCH_ARM,CS_MODE_THUMB|CS_MODE_MCLASS)
    return list(md.disasm(raw[begin-BASE:end-BASE],begin))

def entry_candidates(raw,site,lookback):
    for a in range(site-2, max(BASE+192,site-lookback)-1,-2):
        if u16(raw,a-BASE)&0xfe00 != 0xb400:
            continue
        # Only a push with LR, and exact contiguous decoding through the anchor.
        if not u16(raw,a-BASE)&0x100:
            continue
        code=decode(raw,a,site+4)
        if not code or code[-1].address!=site or code[-1].mnemonic!="bl":
            continue
        # A return or unconditional forward jump before this anchor disqualifies.
        if any(i.mnemonic in ("bx","pop","b","b.w") for i in code[:-1]):
            continue
        yield a

def make_em(raw, supplied):
    e=StockEmulator(raw)
    e.initialize_data()
    calls=[]
    def read(m):
        reg=m.reg(0)
        if reg>0x7f: raise EmulationError("bad RF read register")
        calls.append(["read",reg,supplied])
        return supplied
    def write(m):
        reg=m.reg(0)
        if reg>0x7f: raise EmulationError("bad RF write register")
        calls.append(["write",reg,m.reg(1)&0xffff])
    def delay(m):
        calls.append(["delay",m.reg(0)])
    e.hook_function(RF_R,read,name="synthetic RF read")
    e.hook_function(RF_W,write,name="record RF write")
    e.hook_function(0x0801D010,delay,name="skip nominal us delay")
    e.hook_function(0x0801D000,delay,name="skip nominal ms delay")
    return e,calls

def measure(raw):
    result=[]
    for site,reg in READ_SITES:
        row={"anchor":hex(site),"register":hex(reg),"verified":False,"attempts":[]}
        if bl_target(raw,site-BASE)!=RF_R:
            raise ValueError("read anchor changed")
        for start in entry_candidates(raw,site,36):
            outputs=[]
            try:
                for v in VECTORS:
                    e,c=make_em(raw,v)
                    ret=e.call(start,limit=2500)
                    if c!=[["read",reg,v]]:
                        raise EmulationError("not a one-register read wrapper")
                    outputs.append(ret.r0)
            except EmulationError as exc:
                row["attempts"].append({"entry":hex(start),"reason":str(exc)[:240]})
                continue
            row.update(verified=True,entry=hex(start),input=VECTORS,output=outputs)
            break
        result.append(row)
    return result

def init_candidates(raw):
    result=[]
    seen=set()
    for site in INIT_SITES:
        if bl_target(raw,site-BASE)!=RF_W:
            raise ValueError("write anchor changed")
        for start in entry_candidates(raw,site,160):
            if start in seen: continue
            seen.add(start)
            e,c=make_em(raw,0)
            returned=False
            fault=None
            try:
                ret=e.call(start,limit=12000)
                returned=True
            except EmulationError as exc:
                fault=str(exc)[:300]
            writes=[x[1:] for x in c if x[0]=="write"]
            if writes:
                result.append({"anchor":hex(site),"entry_candidate":hex(start),
                    "returned":returned,"fault":fault,"writes_count":len(writes),
                    "reset_pair_at_start":writes[:2]==[[0,0x8000],[0,0]],
                    "first_writes":writes[:12],"last_writes":writes[-6:],
                    "synthetic_rf_read_value":0,"read_count":sum(x[0]=="read" for x in c)})
            # Entry heuristics are not a proof of function identity.
            if returned and len(writes)>5:break
    return result

def main():
    p=argparse.ArgumentParser()
    p.add_argument("container",type=Path)
    p.add_argument("--output",type=Path,required=True)
    args=p.parse_args()
    data=args.container.read_bytes()
    if len(data)!=118974 or hashlib.sha256(data).hexdigest()!=PACK_SHA:
        raise SystemExit("wrong reference")
    raw=unpack_firmware(data).raw
    if hashlib.sha256(raw).hexdigest()!=RAW_SHA:raise SystemExit("wrong raw")
    pairs=[]
    for value in (0,0x12345678,0xffffffff):
        e,c=make_em(raw,0)
        ret=e.call(RF_PAIR,(value,),limit=2000)
        expected=[["write",0x38,value&65535],["write",0x39,value>>16]]
        if c!=expected:raise SystemExit("pair order mismatch")
        pairs.append({"input":value,"transactions":c,"instructions":ret.instructions})
    report={"reference":RAW_SHA,"scope":"function-level candidate replay; synthetic RF read values and delay hooks; unmapped peripherals fail",
        "register_pair_cases":pairs,"metric_wrappers":measure(raw),
        "init_candidates":init_candidates(raw)}
    args.output.write_text(json.dumps(report,indent=2)+"\n")
    print(json.dumps(report,indent=2))
if __name__=="__main__":main()
