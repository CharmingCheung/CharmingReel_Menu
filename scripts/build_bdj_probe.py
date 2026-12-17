#!/usr/bin/env python3
"""Build original standalone runtime probes; never installs or plays media."""
import argparse
import json
from pathlib import Path
import subprocess
import zipfile

from runtime_common import ABIS, LOCK, ROOT, digest
from native_abis import verify_elf_header, verify_load_segments


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--javac", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--abi", choices=ABIS, default="arm64-v8a")
    parser.add_argument("--disc-prefix", type=Path)
    parser.add_argument("--disc-provenance", type=Path)
    parser.add_argument("--dvd-prefix", type=Path, help="Locked libdvdnav/libdvdread header prefix for the Android menu host")
    parser.add_argument("--dvd-provenance", type=Path, help="DVD library provenance containing header checksums")
    parser.add_argument("--android-host", action="store_true", help="Build the Debug-only native-pthread ART coexistence bridge")
    args = parser.parse_args()
    lock = json.loads(LOCK.read_text())
    ndk = args.ndk.resolve()
    if f"Pkg.Revision = {lock['ndk']}" not in (ndk / "source.properties").read_text():
        raise SystemExit("NDK revision mismatch")
    if bool(args.disc_prefix) != bool(args.disc_provenance):
        raise SystemExit("Disc prefix and provenance must be supplied together")
    if args.android_host and not args.disc_prefix:
        raise SystemExit("Android host probe requires a verified BD-J disc prefix")
    if args.android_host:
        if not args.dvd_prefix or not args.dvd_provenance:
            raise SystemExit("Android host probe requires source-traced libdvdnav/libdvdread headers")
        dvd = json.loads(args.dvd_provenance.read_text())
        if (dvd.get("abi") != args.abi or
                dvd.get("source_lock_sha256") != digest(ROOT / "scripts/native/sources.lock.json")):
            raise SystemExit("DVD header provenance ABI/source lock mismatch")
        headers = {name: expected for name, expected in dvd.get("files", {}).items()
                   if name.startswith(("include/dvdnav/", "include/dvdread/"))}
        if not headers:
            raise SystemExit("Missing DVD header inventory")
        for name, expected in headers.items():
            if digest(args.dvd_prefix / name) != expected:
                raise SystemExit("DVD header checksum mismatch")
    if args.output.exists():
        raise SystemExit("Use a fresh probe output directory")
    output = args.output.resolve()
    classes = output / "classes"
    classes.mkdir(parents=True)
    toolchains = list((ndk / "toolchains/llvm/prebuilt").iterdir())
    if len(toolchains) != 1:
        raise SystemExit("Expected one NDK host toolchain")
    tools = toolchains[0] / "bin"
    sources = ROOT / "scripts/native/bdj"
    cc = tools / f"{ABIS[args.abi][0]}{lock['api']}-clang"
    compiled = []
    command = [str(cc), "-Wall", "-Wextra", "-Werror", "-fPIE", "-pie", "-Wl,-z,max-page-size=16384"]
    if args.android_host:
        command += ["-idirafter", str(args.dvd_prefix / "include")]
    subprocess.run(command + [str(sources / "runtime_probe.c"), "-ldl", "-o", str(output / "runtime_probe")], check=True)
    compiled.append(output / "runtime_probe")
    if args.disc_prefix:
        prefix = args.disc_prefix.resolve()
        manifest = json.loads(args.disc_provenance.read_text())
        if (manifest.get("status") != "built-unverified" or manifest.get("abi") != args.abi
                or manifest.get("source_lock_sha256") != digest(ROOT / "scripts/native/sources.lock.json")
                or manifest.get("builder_sha256") != digest(ROOT / "scripts/build_bdj_disc.py")):
            raise SystemExit("Disc build provenance mismatch")
        if not manifest.get("files"):
            raise SystemExit("Missing disc build inventory")
        for name, expected in manifest["files"].items():
            path = prefix / name
            if not path.resolve().is_relative_to(prefix) or digest(path) != expected:
                raise SystemExit("Disc build artifact mismatch")
        subprocess.run(command + [str(sources / "disc_probe.c"), "-I" + str(prefix / "include"),
                       "-L" + str(prefix / "lib"), "-lbluray", "-o", str(output / "disc_probe")], check=True)
        compiled.append(output / "disc_probe")
        if args.android_host:
            bridge = output / "libcharming_bdj_host_probe.so"
            subprocess.run([str(cc), "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC", "-fvisibility=hidden",
                            "-Wl,-z,max-page-size=16384", "-Wl,-soname,libcharming_bdj_host_probe.so",
                            "-I" + str(prefix / "include"), "-I" + str(args.dvd_prefix / "include"),
                            str(sources / "android_host_probe.c"), "-ldl", "-o", str(bridge)], check=True)
            compiled.append(bridge)
            regression = output / "menu_plane_test"
            subprocess.run(command + ["-I" + str(prefix / "include"), str(sources / "menu_plane_test.c"),
                           "-ldl", "-o", str(regression)], check=True)
            compiled.append(regression)
            transport_test = output / "range_transport_test"
            subprocess.run(command + ["-I" + str(prefix / "include"), str(sources / "range_transport_test.c"),
                           "-ldl", "-o", str(transport_test)], check=True)
            compiled.append(transport_test)
            stream_test = output / "menu_stream_test"
            subprocess.run(command + ["-I" + str(prefix / "include"), str(sources / "menu_stream_test.c"),
                           "-ldl", "-o", str(stream_test)], check=True)
            compiled.append(stream_test)
            dvd_test = output / "menu_dvd_test"
            subprocess.run(command + ["-I" + str(prefix / "include"), str(sources / "menu_dvd_test.c"),
                           "-ldl", "-o", str(dvd_test)], check=True)
            compiled.append(dvd_test)
            checked_test = output / "checked_stream_test"
            subprocess.run(command + [str(sources / "checked_stream_test.c"), "-o", str(checked_test)], check=True)
            compiled.append(checked_test)
            pg_pause_test = output / "pg_pause_queue_test"
            subprocess.run(command + ["-I" + str(prefix / "include"), str(sources / "pg_pause_queue_test.c"),
                           "-ldl", "-o", str(pg_pause_test)], check=True)
            compiled.append(pg_pause_test)
            gfx_accel_test = output / "bdj_graphics_accel_test"
            subprocess.run(command + [str(sources / "bdj_graphics_accel_test.c"), "-o", str(gfx_accel_test)], check=True)
            compiled.append(gfx_accel_test)
            jit_test = output / "jit_policy_test"
            subprocess.run(command + [str(sources / "jit_policy_test.c"), "-ldl", "-o", str(jit_test)], check=True)
            compiled.append(jit_test)
    for binary in compiled:
        verify_elf_header(subprocess.check_output([tools / "llvm-readelf", "-h", binary], text=True), args.abi)
        verify_load_segments(subprocess.check_output([tools / "llvm-readelf", "-lW", binary], text=True), args.abi)
    subprocess.run([str(args.javac), "--release", "8", "-d", str(classes), str(sources / "RuntimeProbe.java")], check=True)
    with zipfile.ZipFile(output / "probe.jar", "w", compression=zipfile.ZIP_DEFLATED) as jar:
        for path in sorted(classes.rglob("*.class")):
            info = zipfile.ZipInfo(path.relative_to(classes).as_posix(), (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            jar.writestr(info, path.read_bytes())
    manifest = {"abi": args.abi, "ndk": lock["ndk"], "builder_sha256": digest(Path(__file__)),
                "source_lock_sha256": digest(LOCK),
                "sources": {p.name: digest(p) for p in sources.iterdir() if p.is_file()},
                "files": {p.name: digest(p) for p in compiled + [output / "probe.jar"]}}
    if args.android_host:
        manifest["dvd_headers"] = headers
        manifest["dvd_provenance_sha256"] = digest(args.dvd_provenance)
    (output / "provenance.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"PASS: original {args.abi} probes built, ABI and ELF alignment checked; no device/runtime execution implied")


if __name__ == "__main__":
    main()
