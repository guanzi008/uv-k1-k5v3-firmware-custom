#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Read-only verification of an experimental K10 application, not an updater."""
import argparse
import hashlib
import json
from pathlib import Path
from elftools.elf.elffile import ELFFile
from verify_image import verify_image, APP_BASE, APP_LIMIT, DEVICE_FLASH_END

BASELINE="ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f"
BL_SHA256="da4e13de1900ab98bdccb3025444cca1d57bd9549a816e09eb87e20f10f2929f"

def inspect(raw_path, elf_path):
    raw=raw_path.read_bytes()
    image=verify_image(raw)
    if APP_BASE!=0x08002000 or APP_LIMIT!=0x0801ff00:
        raise ValueError("unexpected native application bounds")
    pages=(len(raw)+255)//256
    if APP_BASE+pages*256>APP_LIMIT:
        raise ValueError("256 B page-rounded application exceeds boundary")
    with elf_path.open("rb") as f:
        e=ELFFile(f)
        if e["e_machine"]!="EM_ARM":
            raise ValueError("not an ARM ELF")
        sym={s.name:s for s in e.get_section_by_name(".symtab").iter_symbols()}
        def address(name):return int(sym[name]["st_value"])
        if address("_vector_start")!=APP_BASE or address("_stack_top")!=0x20004000:
            raise ValueError("entry or stack boundary changed")
        if address("_flash_image_end")!=APP_BASE+len(raw):
            raise ValueError("ELF/raw flash end mismatch")
        if address("_ram_used_end")>address("_stack_limit"):
            raise ValueError("static RAM overlaps reserved stack")
        if address("_stack_top")-address("_stack_limit")<3840:
            raise ValueError("main stack reserve reduced")
        if address("SysTick_Handler")==address("Default_Handler"):
            raise ValueError("SysTick handler missing")
        for name in ("hal_power_off_pending","hal_system_reset","main"):
            if not APP_BASE<=address(name)&~1<APP_BASE+len(raw):
                raise ValueError("missing power/reset service "+name)
        for seg in e.iter_segments():
            start=int(seg["p_paddr"]);size=int(seg["p_filesz"])
            if size and 0x08000000<=start<DEVICE_FLASH_END:
                if start<APP_BASE or start+size>APP_LIMIT:
                    raise ValueError("load segment overlaps reserved flash")
        tag=sym["k10_firmware_version"]
        sec=e.get_section(tag["st_shndx"])
        offset=int(tag["st_value"])-int(sec["sh_addr"])
        version=sec.data()[offset:offset+int(tag["st_size"])].split(b"\0",1)[0].decode("ascii")
    if version.startswith(("8.01","8.02")):
        raise ValueError("experimental build must not impersonate stock version")
    return {"image":image,"source_commit":BASELINE,"application_tag":version,
            "page_count":pages,"page_rounded_end":hex(APP_BASE+pages*256),
            "static_ram_end":hex(address("_ram_used_end")),
            "main_stack_reserved":address("_stack_top")-address("_stack_limit"),
            "bootloader_reference":{"version":"8.01.10","sha256":BL_SHA256,
                "region":"0x08000000..0x08001fff",
                "identity_page":"0x08001f00..0x08001fff; 104 bytes",
                "normal_cps_erases":"0x08002000..0x0801ffff",
                "observed_admission":{"8.01.49":True,"8.02.16":False,"K10V7":False}},
            "pb7_services_linked":True,"prefix_matches_reference":version[:4]=="8.01",
            "prefix_scope":"Internal application tag only; CPS container identity is checked separately in cps.json.",
            "release_approved":False,"physical_boot":False,
            "warning":"Application layout and linked services only. CPS format checks and the 8.01-family container tag do not establish physical boot or upgrade validation."}
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("raw",type=Path);p.add_argument("elf",type=Path)
    args=p.parse_args()
    print(json.dumps(inspect(args.raw,args.elf),indent=2))
if __name__=="__main__":main()
