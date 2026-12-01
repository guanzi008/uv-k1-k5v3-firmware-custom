#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Replay exact RF functions identified by stock_rf_replay.py.
Report constants and effects, not original instruction bytes.
"""
import argparse
from pathlib import Path
import hashlib,json,struct
from stock_rf_replay import make_em, PACK_SHA, RAW_SHA, unpack_firmware
from emulate_stock import SCRATCH_BASE, EmulationError

def audit(raw):
    out={}
    for label,addr in (("initialization",0x08017fe8),("three_write_helper",0x080187d8),("coefficient_helper",0x08017b10)):
        e,c=make_em(raw,0)
        ret=e.call(addr,limit=12000)
        out[label]={"entry":hex(addr),"transactions":c,"instructions":ret.instructions}
    assert len([x for x in out["initialization"]["transactions"] if x[0]=="write"])==50
    out["metric_bundle"]=[]
    for v in (0,1,0x7f,0x80,0xff,0x100,0x1ff,0x200,0xa55a,0xffff):
        e,c=make_em(raw,v)
        ptrs=[SCRATCH_BASE+0x100+i*0x40 for i in range(4)]
        for ptr in ptrs:e.write(ptr,b"\xa5"*16)
        try:
            ret=e.call(0x08017f98,tuple(ptrs),limit=2500)
        except EmulationError as exc:
            out["metric_bundle"].append({"input":v,"error":str(exc),"transactions":c})
            continue
        out["metric_bundle"].append({"input":v,"returned":True,
             "transactions":c,"outputs":[e.read(ptr,16).hex() for ptr in ptrs],
             "instructions":ret.instructions})
    return out
def main():
    p=argparse.ArgumentParser()
    p.add_argument("container",type=Path)
    p.add_argument("--output",required=True,type=Path)
    a=p.parse_args()
    data=a.container.read_bytes()
    if len(data)!=118974 or hashlib.sha256(data).hexdigest()!=PACK_SHA:raise SystemExit("wrong reference")
    raw=unpack_firmware(data).raw
    if hashlib.sha256(raw).hexdigest()!=RAW_SHA:raise SystemExit("wrong raw")
    report={"reference":RAW_SHA,"scope":"original function execution; all RF reads/writes and delays hooked, synthetic SRAM inputs",
            **audit(raw)}
    a.output.write_text(json.dumps(report,indent=2)+"\n")
    print(json.dumps(report,indent=2))
if __name__=="__main__":main()
