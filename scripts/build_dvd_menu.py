#!/usr/bin/env python3
"""Build the locked DVD navigation pair with byte callbacks and ISO9660 lookup."""
import argparse
import json
import os
from pathlib import Path
import subprocess

from runtime_common import ABIS, ROOT, digest, extract
from dvd_callbacks import patch_dvdread
from dvd_proxy_input import patch as patch_proxy_input
from native_abis import verify_elf_header, verify_load_segments


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("ndk", "cache-dir", "work-dir"):
        parser.add_argument("--"+name, type=Path, required=True)
    parser.add_argument("--abi", choices=ABIS, default="arm64-v8a")
    args = parser.parse_args()
    lock = ROOT / "scripts/native/sources.lock.json"
    sources = json.loads(lock.read_text())["sources"]
    if args.work_dir.exists():
        raise SystemExit("Use a fresh work directory; existing sources are never cleaned")
    if "Pkg.Revision = 27.2.12479018" not in (args.ndk / "source.properties").read_text():
        raise SystemExit("Expected pinned r27c NDK")
    work = args.work_dir.resolve(); work.mkdir(parents=True)
    prefix = work / "prefix"
    tools = args.ndk.resolve() / "toolchains/llvm/prebuilt/linux-x86_64/bin"
    triple, _ = ABIS[args.abi]
    target = "arm-linux-androideabi" if args.abi == "armeabi-v7a" else triple
    env = dict(os.environ, CC=str(tools / f"{triple}24-clang"), AR=str(tools/"llvm-ar"),
               RANLIB=str(tools/"llvm-ranlib"), STRIP=str(tools/"llvm-strip"), CFLAGS="-fPIC -O2",
               LDFLAGS="-Wl,-z,max-page-size=16384", PKG_CONFIG_LIBDIR=str(prefix/"lib/pkgconfig"))
    manifest = {"abi": args.abi, "source_lock_sha256": digest(lock), "builder_sha256": digest(Path(__file__)),
                "patcher_sha256": digest(ROOT/"scripts/dvd_callbacks.py"),
                "iso9660_sha256": digest(ROOT/"scripts/native/dvd_iso9660.h"),
                "proxy_input_sha256": digest(ROOT/"scripts/native/dvd_proxy_input.h"),
                "proxy_patcher_sha256": digest(ROOT/"scripts/dvd_proxy_input.py"), "sources": {}, "commands": []}
    for name in ("libdvdread", "libdvdnav"):
        spec = sources[name]
        archive = next((p for p in args.cache_dir.iterdir() if p.is_file() and p.name.startswith(name+"-")
                        and digest(p) == spec["sha256"]), None)
        if archive is None:
            raise SystemExit("Missing locked source archive: "+name)
        source = work / name; extract(archive, source)
        makefile = source / "Makefile.in"
        text = makefile.read_text()
        import re
        text, count = re.subn(r"-version-info\s+[^\s]+", "-avoid-version", text)
        if count != 1:
            raise SystemExit("Unexpected DVD SONAME contract")
        makefile.write_text(text)
        if name == "libdvdread":
            patch_dvdread(source)
            patch_proxy_input(source)
            udf = source / "src/dvd_udf.c"
            body = udf.read_text()
            signature = "uint32_t UDFFindFile( dvd_reader_t *ctx, const char *filename,\n                      uint32_t *filesize )\n{"
            if body.count(signature) != 1:
                raise SystemExit("Unexpected DVD file lookup contract")
            extension = (ROOT/"scripts/native/dvd_iso9660.h").read_text()
            udf.write_text(body.replace(signature, extension+"\n"+signature+"\n  int iso_only;\n  uint32_t iso = cr_iso_find_file(ctx, filename, filesize, &iso_only);\n  if (iso_only) return iso;"))
        command = ["bash", "configure", "--host="+target, "--prefix="+str(prefix),
                   "--enable-shared", "--disable-static"]
        if name == "libdvdread": command += ["--with-libdvdcss=no"]
        else:
            env["DVDREAD_CFLAGS"] = "-I"+str(prefix/"include")
            env["DVDREAD_LIBS"] = "-L"+str(prefix/"lib")+" -ldvdread"
        manifest["commands"].append(command)
        subprocess.run(command, cwd=source, env=env, check=True)
        subprocess.run(["make", "-j4"], cwd=source, env=env, check=True)
        subprocess.run(["make", "install"], cwd=source, env=env, check=True)
        legal = prefix / "share/licenses" / name; legal.mkdir(parents=True)
        (legal/"COPYING").write_bytes((source/"COPYING").read_bytes())
        manifest["sources"][name] = spec["sha256"]
    for library in (prefix/"lib").glob("*.so"):
        verify_elf_header(subprocess.check_output([tools/"llvm-readelf", "-h", library], text=True), args.abi)
        verify_load_segments(subprocess.check_output([tools/"llvm-readelf", "-lW", library], text=True), args.abi)
    test = work / "dvd_iso9660_test"
    subprocess.run([str(tools/f"{triple}24-clang"), "-Wall", "-Wextra", "-Werror", "-fPIE", "-pie",
                    "-Wl,-z,max-page-size=16384", str(ROOT/"scripts/native/dvd_iso9660_test.c"), "-o", str(test)], check=True)
    manifest["regression_sha256"] = digest(test)
    manifest["files"] = {p.relative_to(prefix).as_posix(): digest(p) for p in prefix.rglob("*") if p.is_file()}
    (work/"provenance.json").write_text(json.dumps(manifest, indent=2)+"\n")
    print("PASS: locked DVD libraries built; ABI and ELF alignment checked; no playback claim")


if __name__ == "__main__":
    main()
