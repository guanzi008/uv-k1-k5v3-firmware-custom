#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify the owner's local ZK resources. Read-only; no writes to a radio."""
import argparse, hashlib, json
from pathlib import Path

def digest(data):
    return hashlib.sha256(data).hexdigest()
def inspect(path, manifest, name):
    spec=manifest["profiles"][name]
    data=path.read_bytes()
    base=manifest["base"]
    if len(data)!=manifest["length"] or digest(data)!=spec["sha256"]:
        raise ValueError(f"{path}: size/SHA-256 does not match {name}")
    def at(addr,n):
        off=addr-base
        if off<0 or off+n>len(data):raise ValueError("out of range")
        return data[off:off+n]
    assert at(manifest["anchor_address"],8).hex()==spec["anchor"]
    patch=manifest["ssb_patch"]
    assert digest(at(patch["base"],patch["length"]))==patch["sha256"]
    n=ink=0
    for lead in range(0xa1,0xf8):
        for trail in range(0xa1,0xff):
            try: bytes((lead,trail)).decode("gb2312")
            except UnicodeDecodeError: continue
            slot=94*(lead-0xa1)+trail-0xa1
            glyph=at(manifest["gb2312_base"]+32*slot,32)
            assert glyph!=b"\xff"*32
            cols=[glyph[i]|glyph[i+16]<<8 for i in range(16)]
            count=sum(col.bit_count() for col in cols)
            start=spec["first_column"]
            crop=cols[start:start+spec["columns"]]
            assert sum((col>>spec["shift"]).bit_count() for col in crop)==count
            n+=1;ink+=count
    assert (n,ink)==(spec["gb2312"],spec["ink_pixels"])
    for c in range(33,127):
        assert at(manifest["ascii_base"]+6*(c-33),6)!=b"\xff"*6
    return data,{"profile":name,"sha256":digest(data),"bytes":len(data),
        "gb2312":n,"ascii":94,"ink_pixels":ink,"crop_preserves_all_pixels":True}
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--v6",type=Path,required=True)
    p.add_argument("--factory",type=Path,required=True)
    a=p.parse_args()
    m=json.loads(Path(__file__).with_name("manifest.json").read_text())
    x,v=inspect(a.v6,m,"v6"); y,f=inspect(a.factory,m,"factory")
    diff=[i+m["base"] for i,(l,r) in enumerate(zip(x,y)) if l!=r]
    delta={"bytes":len(diff),"first_address":min(diff),"last_address":max(diff),
        "affected_4k_sectors":len({i//4096 for i in diff})}
    assert delta==m["difference"]
    print(json.dumps({"preferred":m["preferred"],"v6":v,"factory":f,
                      "difference":delta,"same_ssb_patch":True},indent=2))
if __name__=="__main__":main()
