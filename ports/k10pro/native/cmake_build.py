#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Offline CMake driver for the pinned K10 V7 build; never flashes or packs CPS."""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
import prepare_v7

HERE = Path(__file__).resolve().parent
MARKER = ".k10-native-stage.json"


def run(command, *, cwd=None, report=None):
    print("+ " + shlex.join(map(str, command)), flush=True)
    if report is None:
        subprocess.run(command, cwd=cwd, check=True)
    else:
        result = subprocess.run(command, cwd=cwd, check=True, capture_output=True, text=True)
        # Only publish a report after the verifier completed successfully.
        json.loads(result.stdout)
        report.write_text(result.stdout, encoding="utf-8")


def check_source(source):
    actual = subprocess.check_output(
        ["git", "-C", str(source), "rev-parse", "HEAD"], text=True
    ).strip()
    if actual != prepare_v7.REV:
        raise ValueError(f"V7 ref mismatch: {actual} != {prepare_v7.REV}")
    subprocess.run(
        ["git", "-C", str(source), "cat-file", "-e", prepare_v7.REV + ":v7/Makefile"],
        check=True,
    )


def integration_digest():
    digest = hashlib.sha256(prepare_v7.REV.encode("ascii"))
    # prepare_v7 reads local source/tests/scripts plus the boot contract.
    # Include future native modules automatically, without hashing build output.
    inputs = sorted(p for p in HERE.rglob("*") if p.is_file()
                    and p.suffix in {".c", ".h", ".py", ".def"}
                    and "__pycache__" not in p.parts)
    inputs += [HERE / "CMakeLists.txt", HERE.parent / "BOOT-CONTRACT.md"]
    for path in inputs:
        digest.update(str(path.relative_to(HERE.parent)).encode("utf-8") + b"\0")
        digest.update(path.read_bytes())
    return digest.hexdigest()


def stage(source, build_root):
    check_source(source)
    fingerprint = integration_digest()
    stages = build_root / "stages"
    stages.mkdir(parents=True, exist_ok=True)
    destination = stages / fingerprint
    metadata = {"baseline": prepare_v7.REV, "integration_sha256": fingerprint}
    if destination.exists():
        if not (destination / MARKER).is_file() or json.loads(
                (destination / MARKER).read_text(encoding="utf-8")) != metadata:
            raise ValueError(f"refusing to reuse an unowned stage: {destination}")
        if not (destination / "v7" / "Makefile").is_file():
            raise ValueError(f"incomplete stage: {destination}; use a new build directory")
        return destination / "v7", fingerprint
    # prepare_v7 insists on a nonexistent destination. Only this newly-created
    # temporary directory is ever removed; older stages and user paths are kept.
    temporary = Path(tempfile.mkdtemp(prefix=".preparing-", dir=stages))
    try:
        tree = temporary / "tree"
        prepare_v7.stage(source, tree)
        if integration_digest() != fingerprint:
            raise ValueError("native sources changed while staging; rerun the build")
        (tree / MARKER).write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
        try:
            tree.rename(destination)
        except OSError:
            # A parallel target may have completed the identical stage first.
            if not (destination / MARKER).is_file() or json.loads(
                    (destination / MARKER).read_text(encoding="utf-8")) != metadata:
                raise
    finally:
        shutil.rmtree(temporary)
    return destination / "v7", fingerprint


def make_arguments(args, output):
    return [
        f"BUILD={output}", f"HOST_CC={args.host_cc}", f"PYTHON={sys.executable}",
        f"CROSS_COMPILE={args.cross_compile}",
        f"BK1080={int(args.frontend == 'bk1080')}",
        f"SI4732={int(args.frontend == 'si4732')}",
        f"FT8={int(args.profile != 'scope')}", f"APRS={int(args.profile == 'ft8-aprs')}",
        "DOPPLER=0", "AF_SCOPE=1", "CHANNEL_BOOK=1", "BK_SPECTRUM=1", "CW=1", "WX=1", "KEYPAD=1",
        "EXPERIMENTAL_CONTAINER=0",
    ]


def host_tests(args, staged, output):
    output.mkdir(parents=True, exist_ok=True)
    run([args.make, f"-j{args.jobs}", "test", *make_arguments(args, output)], cwd=staged)
    compiler = shlex.split(args.host_cc)
    common = [*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
              "-Iinclude", "-Ithird_party/k10pro/firmware/include"]
    for test, sources in [
        ("af_scope", ["src/af_scope.c", "src/af_spectro.c", "src/decimal.c"]),
        ("af_spectro", ["src/af_spectro.c", "src/decimal.c"]),
    ]:
        executable = output / (test + "-test")
        run([*common, "-DK10_FEATURE_WX=1", f"tests/test_{test}.c",
             *sources, "-lm", "-o", str(executable)], cwd=staged)
        run([str(executable)], cwd=staged)


def firmware_requirements(args):
    missing = [args.cross_compile + name for name in ("gcc", "objcopy", "size", "nm")
               if not shutil.which(args.cross_compile + name)]
    if missing:
        raise ValueError("Arm toolchain unavailable: " + ", ".join(missing) +
                         "; stage and host-test remain available")
    missing_modules = [name for name in ("elftools", "unicorn", "PIL")
                       if importlib.util.find_spec(name) is None]
    if missing_modules:
        raise ValueError("install the pinned V7 requirements.txt before firmware verification: " +
                         ", ".join(missing_modules))


def firmware(args, staged, output, fingerprint):
    host_tests(args, staged, output)
    raw, elf = output / "k10pro-v7.raw.bin", output / "k10pro-v7.elf"
    run([args.make, f"-j{args.jobs}", "arm", str(raw), *make_arguments(args, output)], cwd=staged)
    reports = output / "reports"
    reports.mkdir(exist_ok=True)
    python = [sys.executable, "-B"]
    features = ["BK_SPECTRUM", "CW", "WX", args.frontend.upper()]
    if args.profile != "scope":
        features.append("FT8")
    if args.profile == "ft8-aprs":
        features.append("APRS")
    for name, command in [
        ("image", ["tools/verify_image.py", str(raw)]),
        ("boot-contract", ["tools/boot_contract.py", str(raw), str(elf)]),
        ("pb7-power-switch", ["tools/replay_power_switch.py", str(elf), "--features", *features]),
    ]:
        run([*python, *command], cwd=staged, report=reports / (name + ".json"))
    for name, script, extra in [
        ("af-scope", "replay_af_scope.py", ["--features", *features]),
        ("fonts", "replay_fonts.py", []),
        ("channelbook", "replay_channelbook.py", ["--features", *features]),
    ]:
        run([*python, "tools/" + script, str(elf), "--output",
             str(reports / (name + ".json")), *extra], cwd=staged)
    destination = args.build_root / "artifacts" / f"{args.frontend}-{args.profile}"
    destination.mkdir(parents=True, exist_ok=True)
    published = {"k10pro.raw.bin": raw, "k10pro.elf": elf}
    published.update({p.name: p for p in reports.glob("*.json")})
    hashes = {}
    for name, source in sorted(published.items()):
        shutil.copyfile(source, destination / name)
        hashes[name] = hashlib.sha256(source.read_bytes()).hexdigest()
    manifest = {
        "baseline": prepare_v7.REV, "integration_sha256": fingerprint,
        "frontend": args.frontend, "profile": args.profile,
        "features": features + ["AF_SCOPE", "CHANNEL_BOOK"], "files": hashes,
        "cps_package": False, "physical_boot_validated": False,
    }
    (destination / "build.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    (destination / "SHA256SUMS").write_text(
        "".join(f"{checksum}  {name}\n" for name, checksum in hashes.items()), encoding="ascii")
    print(f"Verified development RAW/ELF: {destination}\nNo CPS package or physical boot validation.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--action", choices=["check-source", "stage", "host-test", "firmware"], required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--build-root", type=Path)
    parser.add_argument("--frontend", choices=["si4732", "bk1080"], default="si4732")
    parser.add_argument("--profile", choices=["scope", "ft8", "ft8-aprs"], default="ft8")
    parser.add_argument("--make", default="make")
    parser.add_argument("--host-cc", default="cc")
    parser.add_argument("--cross-compile", default="arm-none-eabi-")
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    args.source = args.source.resolve()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        if args.action == "check-source":
            check_source(args.source)
            print(f"V7 baseline verified: {prepare_v7.REV}")
            return 0
        if args.build_root is None:
            parser.error("--build-root is required for staging and builds")
        args.build_root = args.build_root.resolve()
        # Refuse directing build output into either source checkout.
        if (args.build_root in (HERE, HERE.parents[2], args.source) or
                HERE in args.build_root.parents or args.source in args.build_root.parents):
            raise ValueError("build-root must not be the native source directory or inside the V7 checkout")
        if args.action == "firmware":
            firmware_requirements(args)
        staged, fingerprint = stage(args.source, args.build_root)
        print(f"Native stage: {staged}", flush=True)
        if args.action == "stage":
            return 0
        output = args.build_root / args.action / f"{args.frontend}-{args.profile}" / fingerprint
        if args.action == "host-test":
            host_tests(args, staged, output)
        else:
            firmware(args, staged, output, fingerprint)
        return 0
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"K10 native build: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
