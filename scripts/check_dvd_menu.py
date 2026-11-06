#!/usr/bin/env python3
"""Check DVD build inventory, ABI/16KiB, SONAME/dependencies and API24 imports."""
import argparse
import json
from pathlib import Path
import re
import subprocess

from runtime_common import ROOT, digest
from elf_symbols import symbols, SYSTEM
from native_abis import ABI_CONFIGS, verify_elf_header, verify_load_segments


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--abi", choices=ABI_CONFIGS, required=True)
    args = parser.parse_args()
    manifest = json.loads((args.work_dir/"provenance.json").read_text())
    for key, path in {
        "source_lock_sha256": ROOT/"scripts/native/sources.lock.json",
        "builder_sha256": ROOT/"scripts/build_dvd_menu.py",
        "patcher_sha256": ROOT/"scripts/dvd_callbacks.py",
        "iso9660_sha256": ROOT/"scripts/native/dvd_iso9660.h",
        "proxy_input_sha256": ROOT/"scripts/native/dvd_proxy_input.h",
        "proxy_patcher_sha256": ROOT/"scripts/dvd_proxy_input.py",
    }.items():
        if manifest.get(key) != digest(path): raise ValueError("DVD build provenance mismatch: "+key)
    if manifest.get("abi") != args.abi: raise ValueError("DVD ABI provenance mismatch")
    prefix = args.work_dir/"prefix"
    for name, expected in manifest["files"].items():
        path = prefix/name
        if not path.resolve().is_relative_to(prefix.resolve()) or digest(path) != expected:
            raise ValueError("DVD build inventory mismatch")
    tools = args.ndk/"toolchains/llvm/prebuilt/linux-x86_64"
    readelf = tools/"bin/llvm-readelf"
    locations = {name: tools/"sysroot/usr/lib"/ABI_CONFIGS[args.abi]["triple"]/"24"/name for name in SYSTEM}
    libraries = list((prefix/"lib").glob("*.so"))
    if {p.name for p in libraries} != {"libdvdread.so", "libdvdnav.so"}: raise ValueError("Unexpected DVD library set")
    locations.update({p.name: p for p in libraries})
    cache = {}
    def inspect(name):
        if name not in cache:
            path = locations[name]
            dynamic = subprocess.check_output([readelf, "-dW", path], text=True)
            cache[name] = (*symbols(readelf, path), re.findall(r"\(NEEDED\).*\[(.*?)\]", dynamic))
        return cache[name]
    if "dvdread_charming_set_proxy_open" not in inspect("libdvdread.so")[0]:
        raise ValueError("Missing exported directory input hook")
    for library in libraries:
        verify_elf_header(subprocess.check_output([readelf,"-h",library],text=True),args.abi)
        verify_load_segments(subprocess.check_output([readelf,"-lW",library],text=True),args.abi)
        dynamic = subprocess.check_output([readelf,"-dW",library],text=True)
        if re.findall(r"\(SONAME\).*\[(.*?)\]",dynamic) != [library.name]: raise ValueError("DVD SONAME mismatch")
        required = inspect(library.name)[1]
        pending, seen, provided = [library.name], set(), set()
        while pending:
            name = pending.pop()
            if name in seen: continue
            if name not in locations: raise ValueError("Missing DVD dependency: "+name)
            defined, _, dependencies = inspect(name)
            provided.update(defined); seen.add(name); pending.extend(dependencies)
        if required-provided: raise ValueError("Unavailable API24 imports: "+str(sorted(required-provided)))
    test = args.work_dir/"dvd_iso9660_test"
    if digest(test) != manifest["regression_sha256"]: raise ValueError("DVD regression checksum mismatch")
    print(f"PASS: {args.abi}: source inventory, two DVD libraries, SONAME/dependencies, API24 symbols, 16KiB ELF")
    print("Runtime, full menus and a 16KiB kernel require separate device evidence.")


if __name__ == "__main__":
    main()
