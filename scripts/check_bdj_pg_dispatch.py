#!/usr/bin/env python3
"""Link the PG regression against actual objects from a locked BD-J disc build."""
import argparse
import json
from pathlib import Path
import subprocess

from build_bdj_disc import verified_prefix
from runtime_common import ABIS, ROOT, digest
from native_abis import verify_elf_header, verify_load_segments


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--dependencies-dir", type=Path, required=True)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--abi", choices=ABIS, required=True)
    args = parser.parse_args()
    work = args.work_dir.resolve()
    source = work / "source"
    manifest = json.loads((work / "provenance.json").read_text())
    if (manifest.get("status") != "built-unverified" or manifest.get("abi") != args.abi
            or manifest.get("builder_sha256") != digest(ROOT / "scripts/build_bdj_disc.py")):
        raise SystemExit("Disc build provenance mismatch")
    for key, name in [("bluray_sha256", "bluray.c"),
                      ("graphics_controller_sha256", "decoders/graphics_controller.c"),
                      ("graphics_controller_header_sha256", "decoders/graphics_controller.h")]:
        if manifest.get(key) != digest(source / "src/libbluray" / name):
            raise SystemExit("Typed PG source mismatch")
    for name, expected in manifest["files"].items():
        path = work / "prefix" / name
        if not path.resolve().is_relative_to(work / "prefix") or digest(path) != expected:
            raise SystemExit("Disc artifact mismatch")
    deps = verified_prefix(args.dependencies_dir, args.ndk.resolve(), args.abi,
                           ROOT / "scripts/native/sources.lock.json")
    if args.output.exists():
        raise SystemExit("Use a fresh regression output directory")
    args.output.mkdir(parents=True)
    output = args.output.resolve()
    objects = sorted(source.rglob("*.o"))
    if not objects:
        raise SystemExit("Actual libbluray build objects are required")
    tools = args.ndk.resolve() / "toolchains/llvm/prebuilt/linux-x86_64/bin"
    fixture = ROOT / "scripts/native/bdj/pg_dispatch_test.c"
    command = [str(tools / (ABIS[args.abi][0] + "24-clang")), "-Wall", "-Wextra", "-Werror",
               "-fPIE", "-pie", "-Wl,-z,max-page-size=16384", "-I" + str(source / "src"),
               "-I" + str(source / "src/libbluray"), str(fixture), *map(str, objects),
               str(deps / "lib/libfreetype.a"), "-L" + str(deps / "lib"),
               "-ludfread", "-lz", "-ldl", "-lm", "-o", str(output / "pg_dispatch_test")]
    subprocess.run(command, check=True)
    binary = output / "pg_dispatch_test"
    verify_elf_header(subprocess.check_output([tools / "llvm-readelf", "-h", binary], text=True), args.abi)
    verify_load_segments(subprocess.check_output([tools / "llvm-readelf", "-lW", binary], text=True), args.abi)
    record = {"abi": args.abi, "command": command, "fixture_sha256": digest(fixture),
              "checker_sha256": digest(Path(__file__)),
              "disc_provenance_sha256": digest(work / "provenance.json"),
              "dependencies_provenance_sha256": digest(args.dependencies_dir / "provenance.json"),
              "objects": {str(p.relative_to(source)): digest(p) for p in objects},
              "binary_sha256": digest(binary)}
    (output / "provenance.json").write_text(json.dumps(record, indent=2) + "\n")
    print("PASS: real libbluray PG regression linked; ABI/16KiB ELF checked. Run on Android separately.")


if __name__ == "__main__":
    main()
