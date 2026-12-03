#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build and replay the resident K10 Pro firmware in a disposable directory."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

PORT = Path(__file__).resolve().parent
ROOT = PORT.parents[1]
ARCHIVE = ROOT.parents[1]
RESEARCH = ROOT.parent / "uv-k10pro-firmware"
STOCK = ARCHIVE / "display-8.01.49/v6-full-fonts/source/inputs/K10PRO_CHI_v8.01.49_publish.bin"
BACKUP = ARCHIVE / "uv-k10pro-backup-r54vddNR/外置NOR"
NOR = BACKUP / "NOR-UART-4MiB-2026-12-01/NOR-0x000000-0x3FFFFF.bin"
USB_NOR = BACKUP / "NOR-USB-0x000000-0x1FEFFF-2026-11-28.bin"
FACTORY_FONT = BACKUP.parent / "原厂资源/NOR-0x050000-0x0AFFFF.bin"
V6_FONT = ARCHIVE / "display-8.01.49/v6-full-fonts/K10PRO_CHI_8.01.49_full_fonts.zip"


def existing(path):
    return path if path.is_file() else None


def revision(path):
    if not path.is_dir():
        return None
    result = subprocess.run(["git", "rev-parse", "HEAD"], cwd=path, text=True, capture_output=True)
    return result.stdout.strip() if result.returncode == 0 else None


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest() if path and path.is_file() else None


def run(args):
    checks = {}
    chinese_ui = bool(args.factory_font and args.v6_fonts)
    inputs = {"stock": bool(args.stock), "nor": bool(args.nor), "v7_reference": args.reference,
              "chinese_ui": chinese_ui, "android_apk": bool(args.apk)}
    revisions = {"firmware": revision(ROOT), "research": revision(args.research)}
    hashes = {
        "stock_firmware": digest(args.stock),
        "nor": digest(args.nor),
        "ft8_pcm": digest(args.research / "v7/tests/ft8-1234-8k.pcm"),
        "reference_nor": digest(args.reference_nor) if args.reference else None,
        "factory_font": digest(args.factory_font) if chinese_ui else None,
        "v6_font": digest(args.v6_fonts) if chinese_ui or args.reference else None,
        "android_apk": digest(args.apk),
    }

    def run_step(name, command, *, cwd=ROOT):
        result = subprocess.run([str(item) for item in command], cwd=cwd, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        if result.returncode:
            checks[name] = {"status": "failed", "exit": result.returncode}
            print(f"{name}: failed", file=sys.stderr, flush=True)
            print("\n".join(result.stdout.splitlines()[-25:]), file=sys.stderr)
            return False
        checks[name] = {"status": "passed"}
        for region, value in re.findall(r"(?m)^\s*(RAM|FLASH):\s*(\d+) B\s", result.stdout):
            checks[name][region] = int(value)
        if name in ("arm_ft8", "arm_ft8_tx"):
            stack = re.search(r"stack high-water (\d+) B, (\d+) B margin", result.stdout)
            instructions = re.search(r"(\d+) Thumb instructions", result.stdout)
            if stack and instructions:
                checks[name].update(stack_bytes=int(stack[1]), stack_margin_bytes=int(stack[2]),
                                    representative_dma_instructions=int(instructions[1]))
        if name == "arm_broadcast":
            fm_cases = re.search(r"(\d+) FM start frequencies, tuner commands, and BK4829 audio mute matched", result.stdout)
            if fm_cases:
                checks[name]["stock_fm_start_cases"] = int(fm_cases[1])
        if name == "arm_bluetooth":
            phone = re.search(r"(\d+) exact NOR reads, (\d+) write/readback pairs", result.stdout)
            if phone:
                checks[name].update(android_stock_nor_reads=int(phone[1]), android_write_readbacks=int(phone[2]))
        if name == "arm_ssb":
            patch = re.search(r"(\d+) stock frames through SPI2/DMA and PB8/PB9", result.stdout)
            if patch:
                checks[name]["stock_patch_frames"] = int(patch[1])
        if name == "arm_radio_cycles":
            for section, payload in re.findall(r"(?m)^(\w+): (\{.*\})$", result.stdout):
                checks[name][section] = json.loads(payload)
        if name in ("arm_tx", "arm_ft8_tx"):
            ptt_cases = re.search(r"(\d+) PTT cases matched for FM/CW", result.stdout)
            if ptt_cases:
                checks[name]["stock_ptt_cases"] = int(ptt_cases[1])
        if name == "host_and_p1":
            cuts = re.search(r"(\d+) channel and (\d+) configuration full/torn", result.stdout)
            if cuts:
                checks[name].update(channel_power_cuts=int(cuts[1]), configuration_power_cuts=int(cuts[2]))
            aprs = re.search(r"(\d+) APRS append and (\d+) APRS overwrite", result.stdout)
            if aprs:
                checks[name].update(aprs_append_power_cuts=int(aprs[1]), aprs_overwrite_power_cuts=int(aprs[2]))
            picture = re.search(r"K10 memory picture: (\d+) full/torn power interruptions", result.stdout)
            if picture:
                checks[name]["picture_power_cuts"] = int(picture[1])
        if name in ("arm_aprs_tx", "arm_aprs_tx_specialized"):
            bits = re.search(r"(\d+) AX.25/NRZI timer bits", result.stdout)
            if bits:
                checks[name]["timer_bits"] = int(bits[1])
            sms = re.search(r"(\d+) on-air bits", result.stdout)
            if sms:
                checks[name]["message_bits"] = int(sms[1])
        if name == "arm_aprs_reply":
            replies = re.search(r"(\d+) ACK/AA timer bits, (\d+) input filters, (\d+) conflicts", result.stdout)
            if replies:
                checks[name].update(timer_bits=int(replies[1]), input_filters=int(replies[2]),
                                    conflicts=int(replies[3]))
        if name.startswith("arm_menu_"):
            menus = re.search(r"(\d+) menu titles on both factory and v6 atlases", result.stdout)
            if menus:
                checks[name]["menu_titles_per_font_bank"] = int(menus[1])
        print(f"{name}: passed", flush=True)
        return True

    def replay(script, stage, *values):
        executable = stage / "f4hwn.k10pro.elf"
        command = [sys.executable, "-B", PORT / f"replay_resident{script}.py", executable, *values]
        return run_step(f"arm_{script.lstrip('_') or 'startup'}", command)

    def image(name, stage):
        return run_step(name, [sys.executable, "-B", PORT / "research/tools/verify_image.py", "--layout", "resident",
                               stage / "f4hwn.k10pro.bin"])

    with tempfile.TemporaryDirectory(prefix="k10pro-mainline-", dir="/tmp") as work:
        out = Path(work)
        target, replay_build, legacy = (out / sub for sub in ("k10", "replay", "fusion"))
        target_ready = run_step("configure_k10", ["cmake", "--preset", "K10Pro", "-B", target])
        target_ready = target_ready and run_step("build_k10", ["cmake", "--build", target, "-j", args.jobs])
        replay_ready = run_step("configure_replay", ["cmake", "--preset", "K10Pro", "-DENABLE_LTO=OFF", "-B", replay_build])
        replay_ready = replay_ready and run_step("build_replay", ["cmake", "--build", replay_build, "-j", args.jobs])
        tx_build, tx_replay = out / "tx", out / "tx-replay"
        tx_ready = run_step("configure_tx", ["cmake", "--preset", "K10ProTx", "-B", tx_build])
        tx_ready = tx_ready and run_step("build_tx", ["cmake", "--build", tx_build, "-j", args.jobs])
        tx_replay_ready = run_step("configure_tx_replay", ["cmake", "--preset", "K10ProTx",
                                                         "-DENABLE_LTO=OFF", "-DENABLE_SPECTRUM=OFF", "-B", tx_replay])
        tx_replay_ready = tx_replay_ready and run_step("build_tx_replay", ["cmake", "--build", tx_replay, "-j", args.jobs])
        aprs_build, aprs_replay = out / "aprs", out / "aprs-replay"
        aprs_ready = run_step("configure_aprs", ["cmake", "--preset", "K10ProAprs", "-B", aprs_build])
        aprs_ready = aprs_ready and run_step("build_aprs", ["cmake", "--build", aprs_build, "-j", args.jobs])
        aprs_replay_ready = run_step("configure_aprs_replay", ["cmake", "--preset", "K10ProAprs",
                                                               "-DENABLE_LTO=OFF", "-B", aprs_replay])
        aprs_replay_ready = aprs_replay_ready and run_step("build_aprs_replay", ["cmake", "--build", aprs_replay, "-j", args.jobs])
        ft8_build, ft8_replay = out / "ft8", out / "ft8-replay"
        ft8_ready = run_step("configure_ft8", ["cmake", "--preset", "K10ProFt8", "-B", ft8_build])
        ft8_ready = ft8_ready and run_step("build_ft8", ["cmake", "--build", ft8_build, "-j", args.jobs])
        ft8_replay_ready = run_step("configure_ft8_replay", ["cmake", "--preset", "K10ProFt8",
                                                           "-DENABLE_LTO=OFF", "-DENABLE_SPECTRUM=OFF",
                                                           "-B", ft8_replay])
        ft8_replay_ready = ft8_replay_ready and run_step("build_ft8_replay", ["cmake", "--build", ft8_replay, "-j", args.jobs])
        ft8_tx, ft8_tx_replay = out / "ft8-tx", out / "ft8-tx-replay"
        ft8_tx_ready = run_step("configure_ft8_tx", ["cmake", "--preset", "K10ProFt8Tx", "-B", ft8_tx])
        ft8_tx_ready = ft8_tx_ready and run_step("build_ft8_tx", ["cmake", "--build", ft8_tx, "-j", args.jobs])
        ft8_tx_replay_ready = run_step("configure_ft8_tx_replay", ["cmake", "--preset", "K10ProFt8Tx",
                                                                 "-DENABLE_LTO=OFF", "-DENABLE_FMRADIO=OFF",
                                                                 "-DENABLE_FEAT_F4HWN_SLEEP=OFF", "-B", ft8_tx_replay])
        ft8_tx_replay_ready = ft8_tx_replay_ready and run_step("build_ft8_tx_replay",
                                                              ["cmake", "--build", ft8_tx_replay, "-j", args.jobs])
        ft8_band = out / "ft8-band"
        ft8_band_ready = args.nor and run_step("configure_ft8_band_replay", [
            "cmake", "--preset", "K10ProFt8Tx", f"-DCMAKE_PROJECT_INCLUDE={PORT / 'radio-replay.cmake'}", "-B", ft8_band,
        ])
        ft8_band_ready = ft8_band_ready and run_step("build_ft8_band_replay", ["cmake", "--build", ft8_band, "-j", args.jobs])
        sat_build, sat_replay = out / "sat", out / "sat-replay"
        sat_ready = run_step("configure_sat", ["cmake", "--preset", "K10ProSat", "-B", sat_build])
        sat_ready = sat_ready and run_step("build_sat", ["cmake", "--build", sat_build, "-j", args.jobs])
        sat_replay_ready = run_step("configure_sat_replay", ["cmake", "--preset", "K10ProSat",
                                                           "-DENABLE_LTO=OFF", "-DENABLE_SPECTRUM=OFF",
                                                           "-B", sat_replay])
        sat_replay_ready = sat_replay_ready and run_step("build_sat_replay", ["cmake", "--build", sat_replay, "-j", args.jobs])
        if run_step("configure_fusion", ["cmake", "--preset", "Fusion", "-DK10PRO_ALLOW_LEGACY_BUILD=ON", "-B", legacy]):
            run_step("build_fusion", ["cmake", "--build", legacy, "-j", args.jobs])

        nor_arg = ["--nor", args.nor] if args.nor else []
        stock_arg = ["--stock", args.stock, "--research", args.research] if args.stock else []
        run_step("host_and_p1", ["make", "-C", PORT, "test", "verify", f"BUILD={out / 'p1'}", "KEYPAD=1", "RF_PROBE=1",
                                 f"PYTHON={sys.executable}", *([f"NOR={args.nor}"] if args.nor else [])])
        if target_ready:
            image("image", target)
            replay("_softfp", target)
            adc_arg = ["--adc-elf", replay_build / "f4hwn.k10pro.elf"] if replay_ready else []
            if replay_ready and args.nor:
                adc_arg.extend(["--display-nor", args.nor])
            replay("", target, *adc_arg)
            replay("_scan", target, *nor_arg)
        if replay_ready:
            replay("_rx", replay_build, *stock_arg, *(nor_arg if args.stock else []))
            replay("_signaling", replay_build, *stock_arg)
            replay("_gnss", replay_build)
            replay("_font", replay_build)
            replay("_cps", replay_build)
            replay("_bluetooth", replay_build, *stock_arg, *nor_arg,
                   *(["--apk", args.apk] if args.apk else []))
            if args.nor:
                replay("_spectrum", replay_build, args.nor)
            replay("_memory", replay_build)
            replay("_broadcast", replay_build, *nor_arg, *(["--stock", args.stock] if args.stock else []),
                   "--research", args.research)
            replay("_audio", replay_build)
            replay("_cw", replay_build)
            replay("_aprs", replay_build)
        if tx_ready:
            image("image_tx", tx_build)
            sample = ARCHIVE / "PY32F071C1BT6-flash.bin"
            if sample.is_file():
                boot_report = out / "tx-bl.json"
                if run_step("tx_bl_boundary", [sys.executable, "-B", PORT / "package_cps.py",
                                             tx_build / "f4hwn.k10pro.elf", tx_build / "f4hwn.k10pro.bin",
                                             "--verify-only", "--boundary", "--report", boot_report]):
                    boundary = json.loads(boot_report.read_text())["application_boundary"]
                    checks["tx_bl_boundary"]["application_bytes"] = boundary["maximum_image_bytes"]
                    checks["tx_bl_boundary"]["acknowledged_blocks"] = {
                        result["transport"]: result["acknowledged_blocks"] for result in boundary["upgrade_replay"]
                    }
        if tx_replay_ready:
            replay("_tx", tx_replay, *nor_arg, *stock_arg)
            if args.stock:
                replay("_weather", tx_replay, *stock_arg, "--research", args.research)
                replay("_weather_alert", tx_replay, *stock_arg, "--research", args.research)
                replay("_alarm", tx_replay, *stock_arg, "--research", args.research)
                if args.nor:
                    replay("_side_keys", tx_replay, *stock_arg, *nor_arg, "--research", args.research)
            if args.nor:
                run_step("arm_si4732_cw_tx", [sys.executable, "-B", PORT / "replay_resident_si4732_decoders.py",
                                              tx_replay / "f4hwn.k10pro.elf", args.nor])
            run_step("arm_aprs_tx", [sys.executable, "-B", PORT / "replay_resident_aprs.py",
                                     tx_replay / "f4hwn.k10pro.elf", "--tx"])
        if aprs_ready:
            image("image_aprs", aprs_build)
        if aprs_replay_ready:
            executable = aprs_replay / "f4hwn.k10pro.elf"
            run_step("arm_tx_specialized", [sys.executable, "-B", PORT / "replay_resident_tx.py", executable, *nor_arg])
            run_step("arm_aprs_tx_specialized", [sys.executable, "-B", PORT / "replay_resident_aprs.py", executable, "--tx"])
            replay("_aprs_reply", aprs_replay)
        if ft8_ready:
            image("image_ft8", ft8_build)
        if ft8_replay_ready:
            pcm = args.research / "v7/tests/ft8-1234-8k.pcm"
            run_step("arm_ft8", [sys.executable, "-B", PORT / "replay_resident_ft8.py",
                                 ft8_replay / "f4hwn.k10pro.elf", pcm])
            if args.nor:
                run_step("arm_si4732_ft8", [sys.executable, "-B", PORT / "replay_resident_si4732_decoders.py",
                                           ft8_replay / "f4hwn.k10pro.elf", args.nor, "--pcm", pcm])
        if ft8_tx_ready:
            image("image_ft8_tx", ft8_tx)
        if ft8_band_ready:
            replay("_band_gpio", ft8_band, *nor_arg)
            replay("_radio_cycles", ft8_band, *nor_arg, "--jobs", args.jobs)
            if args.stock:
                replay("_ssb", ft8_band, *nor_arg, *stock_arg)
        if ft8_tx_replay_ready:
            run_step("arm_ft8_tx", [sys.executable, "-B", PORT / "replay_resident_ft8.py",
                                    ft8_tx_replay / "f4hwn.k10pro.elf", args.research / "v7/tests/ft8-1234-8k.pcm",
                                    "--tx", *nor_arg, *stock_arg])
        if sat_ready:
            image("image_sat", sat_build)
        if sat_replay_ready:
            replay("_satellite", sat_replay)

        if chinese_ui:
            for suffix, stage, ready in (("k10", target, target_ready), ("tx", tx_build, tx_ready),
                                         ("aprs", aprs_build, aprs_ready),
                                         ("ft8_tx", ft8_tx, ft8_tx_ready),
                                         ("ft8", ft8_build, ft8_ready), ("sat", sat_build, sat_ready),
                                         ("startup", replay_build, replay_ready)):
                if ready:
                    run_step(f"arm_menu_{suffix}", [sys.executable, "-B", PORT / "replay_resident_zh.py",
                                                    stage / "f4hwn.k10pro.elf", "--factory-font",
                                                    args.factory_font, "--v6-fonts", args.v6_fonts])

        if args.reference:
            for frontend, bk1080 in (("si4732", 0), ("bk1080", 1)):
                command = ["make", "-C", args.research / "v7", "-j", args.jobs, "test", "verify", "compare-stock",
                           f"BUILD={out / frontend}", f"BK1080={bk1080}", f"PYTHON={sys.executable}",
                           f"STOCK={args.stock}", f"NOR={args.reference_nor}"]
                if args.v6_fonts:
                    command.append(f"V6_FONTS={args.v6_fonts}")
                run_step(f"v7_stock_{frontend}", command)

    data = {"revisions": revisions, "inputs": inputs, "sha256": hashes, "checks": checks}
    if args.report:
        args.report.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    totals = sum(case["status"] == "passed" for case in checks.values())
    print(f"{totals}/{len(checks)} verification steps passed")
    return totals != len(checks)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stock", type=Path, default=existing(STOCK))
    parser.add_argument("--nor", type=Path, default=existing(NOR))
    parser.add_argument("--research", type=Path, default=RESEARCH)
    parser.add_argument("--reference", action="store_true", help="Also run the v7 stock suite for both broadcast frontends")
    parser.add_argument("--reference-nor", type=Path, default=existing(USB_NOR))
    parser.add_argument("--factory-font", type=Path, default=existing(FACTORY_FONT))
    parser.add_argument("--v6-fonts", type=Path, default=existing(V6_FONT))
    parser.add_argument("--apk", type=Path, help="Official Android 1.1.0-68 APK for the K8 table and native CRC")
    parser.add_argument("--jobs", type=int, default=6)
    parser.add_argument("--report", type=Path)
    options = parser.parse_args()
    for field in ("stock", "nor", "research", "reference_nor", "factory_font", "v6_fonts", "apk", "report"):
        value = getattr(options, field)
        if value is not None:
            setattr(options, field, value.resolve())
    if options.jobs < 1:
        parser.error("--jobs must be positive")
    if options.reference and not (options.stock and options.reference_nor):
        parser.error("--reference requires --stock and --reference-nor")
    if options.apk and not (options.stock and options.nor):
        parser.error("--apk requires --stock and --nor")
    sys.exit(run(options))
