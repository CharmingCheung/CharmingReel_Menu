#!/usr/bin/env python3
"""Verify shipped disc-menu assets, actual ELF bytes and JNI retention in an APK."""
import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile

from runtime_common import ROOT
from elf_symbols import symbols, SYSTEM
from native_abis import ABI_CONFIGS, verify_elf_header, verify_load_segments
from package_bdj_runtime import PRELOAD, DEVELOPMENT_FILES


def inspect_bundle(manifest, archive_bytes, abi):
    if (manifest.get("schema") != 1 or manifest.get("abi") != abi or
            manifest.get("status") != "experimental-bundled"):
        raise ValueError("Wrong shipped runtime ABI/schema/status")
    if hashlib.sha256(archive_bytes).hexdigest() != manifest["archive_sha256"]:
        raise ValueError("Shipped runtime archive checksum differs")
    with zipfile.ZipFile(io.BytesIO(archive_bytes)) as archive:
        names = archive.namelist()
        if len(names) != len(set(names)) or set(names) != set(manifest["files"]):
            raise ValueError("Shipped runtime inventory differs")
        payload = {}
        for name in names:
            if (name.startswith("/") or "\\" in name or
                    any(part in ("", ".", "..") for part in name.split("/"))):
                raise ValueError("Unsafe runtime member")
            content = archive.read(name)
            metadata = manifest["files"][name]
            if len(content) != metadata["size"] or hashlib.sha256(content).hexdigest() != metadata["sha256"]:
                raise ValueError("Runtime member checksum differs: " + name)
            payload[name] = content
    required = {"jre/release", "jre/lib/server/libjvm.so", "native/libcharming_bdj_host_probe.so",
                "native/libbluray.so", "native/libdvdread.so", "native/libdvdnav.so", "native/libudfread.so",
                "native/libc++_shared.so", "java/libbluray-j2se-1.3.4.jar", "java/libbluray-awt-j2se-1.3.4.jar",
                "preload.list", "provenance.json", "packaging.json", "licenses/libbluray/COPYING",
                "licenses/dvd-menu/libdvdnav/COPYING", "licenses/dvd-menu/libdvdread/COPYING"}
    required.update("jre/" + name for name in PRELOAD)
    if not required <= payload.keys() or not any(name.startswith("jre/legal/java.base/") for name in payload):
        raise ValueError("Incomplete runtime or license inventory")
    if DEVELOPMENT_FILES & payload.keys():
        raise ValueError("JDK development files leaked into runtime bundle")
    if payload["preload.list"].decode().splitlines() != PRELOAD:
        raise ValueError("Unexpected runtime preload order")
    if any(name.endswith((".debuginfo", ".class")) or "navigation-trace" in name or
           name.endswith(("probe.jar", "/runtime_probe", "/disc_probe")) for name in payload):
        raise ValueError("Probe/debug payload in bundled runtime")
    records = json.loads(payload["provenance.json"])
    for name in ("runtime", "disc", "bridge", "dependencies", "dvd"):
        expected = (json.loads((ROOT / "dependencies/bdj-runtime.lock.json").read_text())["abis"][abi]["source_lock_sha256"]
                    if name == "runtime" else hashlib.sha256((ROOT / "scripts/native" / ("menu-platform.lock.json" if name == "bridge" else "sources.lock.json")).read_bytes()).hexdigest())
        if records[name]["abi"] != abi or records[name]["source_lock_sha256"] != expected:
            raise ValueError("Bundled source provenance mismatch")
    # Refuse silently shipping an old local menu bundle after C/header edits.
    for name, builder in (("disc", "build_bdj_disc.py"), ("bridge", "build_bdj_probe.py"), ("dvd", "build_dvd_menu.py")):
        if records[name]["builder_sha256"] != hashlib.sha256((ROOT / "scripts" / builder).read_bytes()).hexdigest():
            raise ValueError("Outdated bundled menu builder: " + name)
    for name, expected in records["bridge"]["sources"].items():
        if hashlib.sha256((ROOT / "scripts/native/bdj" / name).read_bytes()).hexdigest() != expected:
            raise ValueError("Outdated bundled menu bridge: " + name)
    return payload


def verify(apk_path, ndk, abi, exact_abi=True):
    with zipfile.ZipFile(apk_path) as apk:
        abis = {name.split('/')[2] for name in apk.namelist() if name.startswith("assets/bdj/") and name.endswith("/manifest.json")}
        if abi not in abis or exact_abi and abis != {abi}:
            raise ValueError("Wrong disc-menu asset ABIs")
        payload = inspect_bundle(json.loads(apk.read(f"assets/bdj/{abi}/manifest.json")),
                                 apk.read(f"assets/bdj/{abi}/runtime.zip"), abi)
        dex = b"".join(apk.read(name) for name in apk.namelist() if re.fullmatch(r"classes\d*\.dex", name))
        if b"Lapp/charmingreel/android/feature/playback/disc/DiscMenuNative;" not in dex:
            raise ValueError("R8 removed/renamed disc-menu JNI descriptor")
    verify_native(payload, ndk, abi)


def verify_native(payload, ndk, abi):
    toolchain, = (ndk / "toolchains/llvm/prebuilt").iterdir()
    readelf = toolchain / "bin/llvm-readelf"
    with tempfile.TemporaryDirectory() as directory:
        locations = {}
        for index, (name, content) in enumerate(payload.items()):
            if not name.endswith(".so"):
                continue
            path = Path(directory) / str(index)
            path.write_bytes(content)
            basename = Path(name).name
            if basename in locations and locations[basename].read_bytes() != content:
                raise ValueError("Conflicting runtime libraries: " + basename)
            locations[basename] = path
            verify_elf_header(subprocess.check_output([readelf, "-h", path], text=True), abi)
            verify_load_segments(subprocess.check_output([readelf, "-lW", path], text=True), abi)
            sections = subprocess.check_output([readelf, "-SW", path], text=True)
            names = re.findall(r"^\s*\[\s*\d+\]\s+(\S+)", sections, re.MULTILINE)
            if any(name == ".symtab" or name.startswith((".debug_", ".zdebug_")) for name in names):
                raise ValueError("Unstripped bundled library: " + basename)
        bundled = set(locations)
        for name in SYSTEM:
            locations[name] = toolchain / "sysroot/usr/lib" / ABI_CONFIGS[abi]["triple"] / "24" / name
        cache = {}
        def inspect(name):
            if name not in locations:
                raise ValueError("Missing bundled runtime dependency: " + name)
            if name not in cache:
                dynamic = subprocess.check_output([readelf, "-dW", locations[name]], text=True)
                cache[name] = (*symbols(readelf, locations[name]), re.findall(r"\(NEEDED\).*\[(.*?)\]", dynamic))
            return cache[name]
        for library in bundled:
            pending, seen, provided = [library], set(), set()
            while pending:
                name = pending.pop()
                if name in seen:
                    continue
                defined, _, needed = inspect(name)
                provided.update(defined)
                seen.add(name)
                pending.extend(needed)
            missing = inspect(library)[1] - provided
            if missing:
                raise ValueError(f"Unavailable API24 imports in {library}: {sorted(missing)}")
        exports = inspect("libcharming_bdj_host_probe.so")[0]
        if "Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_runStreamMenu" not in exports:
            raise ValueError("Missing disc-menu host JNI export")
    print(f"PASS: {abi} bundled menu runtime, inventories, licenses, JNI, stripped ELF/alignment and API24 symbol closure")
    print("Real Release menu execution and a 16 KiB kernel require separate device evidence.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--apk", type=Path, required=True)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--abi", choices=ABI_CONFIGS, required=True)
    parser.add_argument("--allow-extra-asset-abis", action="store_true")
    args = parser.parse_args()
    verify(args.apk, args.ndk, args.abi, not args.allow_extra_asset_abis)
