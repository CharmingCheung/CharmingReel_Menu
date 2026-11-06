#!/usr/bin/env python3
"""Stage a source-traceable disc-menu runtime for Debug and Release builds.

Does not rebuild inputs, download binaries, approve distribution, or package probes.
The supplied image/prefix must match their original build inventories byte for byte.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile

from native_abis import ABI_CONFIGS, verify_elf_header, verify_load_segments

ROOT = Path(__file__).resolve().parents[1]
DEVELOPMENT_FILES = {"jre/lib/src.zip", "jre/lib/ct.sym"}

SYSTEM = {"libc.so", "libm.so", "libdl.so", "liblog.so", "libz.so", "libandroid.so"}
PRELOAD = ["lib/server/libjvm.so", *[f"lib/lib{name}.so" for name in
    ("java", "jimage", "net", "nio", "zip", "awt", "awt_headless", "freetype",
     "fontmanager", "mlib_image", "lcms", "verify")]]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def package(args):
    payload = {}
    records = {}

    def record(name, path, lock):
        data = json.loads(path.read_text())
        if data.get("abi") != args.abi or data.get("source_lock_sha256") != (digest(lock) if isinstance(lock, Path) else lock):
            raise ValueError(f"{name} ABI/source lock mismatch")
        records[name] = data
        return data

    def add(name, path, expected=None):
        if name in payload or not path.is_file():
            raise ValueError(f"Missing/duplicate bundle input: {name}")
        content = path.read_bytes()
        if expected is not None and hashlib.sha256(content).hexdigest() != expected:
            raise ValueError(f"Build inventory checksum mismatch: {name}")
        payload[name] = content

    runtime_lock = json.loads((ROOT / "dependencies/bdj-runtime.lock.json").read_text())
    runtime = record("runtime", args.runtime_provenance, runtime_lock["abis"][args.abi]["source_lock_sha256"])
    # Early source-traced images still request X11 or lack the AWT field-cache
    # initializers needed by BDToolkit. Inventory/ELF checks alone cannot detect this.
    required_awt = {
        "src/java.desktop/unix/native/libawt/awt/" + name for name in (
            "awt_LoadLibrary.c", "android_BDJ_initIDs.c", "android_BDJ_events.c",
            "android_BDJ_insets.c", "android_BDJ_legacy_event.c",
            "android_BDJ_focus_initIDs.c", "android_BDJ_splash.c",
        )
    }
    applied = {patch["name"] for patch in runtime["patches"] if isinstance(patch, dict)}
    if required_awt - applied:
        raise ValueError("Runtime lacks Android BD-J AWT compatibility patches: " +
                         ", ".join(sorted(required_awt - applied)))
    disc = record("disc", args.disc_provenance, ROOT / "scripts/native/sources.lock.json")
    bridge = record("bridge", args.bridge_dir / "provenance.json", ROOT / "scripts/native/menu-platform.lock.json")
    dependencies = record("dependencies", args.dependencies_dir / "provenance.json", ROOT / "scripts/native/sources.lock.json")
    # Keep the original build records even when a later builder revision exists.
    # Their hashes identify the exact historical builder; never relabel an old image.
    for name, expected in runtime["image_files"].items():
        if not name.startswith(("lib/", "conf/", "legal/")) or name.endswith(".debuginfo"):
            continue
        add("jre/" + name, args.runtime_image / name, expected)
    if not any(n.startswith("jre/legal/java.base/") for n in payload):
        raise ValueError("Missing OpenJDK legal notices")
    add("jre/release", args.runtime_image / "release", runtime["image_files"]["release"])
    for name, expected in disc["files"].items():
        if name == "lib/libbluray.so":
            add("native/libbluray.so", args.disc_prefix / name, expected)
        elif name.startswith("share/java/"):
            add("java/" + Path(name).name, args.disc_prefix / name, expected)
        elif name.startswith("share/licenses/"):
            add("licenses/" + name.removeprefix("share/licenses/"), args.disc_prefix / name, expected)
    add("native/libcharming_bdj_host_probe.so", args.bridge_dir / "libcharming_bdj_host_probe.so",
        bridge["files"]["libcharming_bdj_host_probe.so"])
    prefix = args.dependencies_dir / "prefix"
    add("native/libudfread.so", prefix / "lib/libudfread.so", dependencies["files"]["lib/libudfread.so"])
    if args.dvd_dir:
        dvd = record("dvd", args.dvd_dir / "provenance.json", ROOT / "scripts/native/sources.lock.json")
        if (dvd.get("builder_sha256") != digest(ROOT / "scripts/build_dvd_menu.py") or
                dvd.get("iso9660_sha256") != digest(ROOT / "scripts/native/dvd_iso9660.h") or
                dvd.get("proxy_input_sha256") != digest(ROOT / "scripts/native/dvd_proxy_input.h")):
            raise ValueError("DVD menu builder/ISO9660 patch mismatch")
        for library in ("libdvdread.so", "libdvdnav.so"):
            name = "lib/"+library
            add("native/"+library, args.dvd_dir / "prefix" / name, dvd["files"][name])
        for name, expected in dvd["files"].items():
            if name.startswith("share/licenses/"):
                add("licenses/dvd-menu/"+name.removeprefix("share/licenses/"), args.dvd_dir / "prefix" / name, expected)
    else:
        raise ValueError("Standalone menu packaging requires its verified DVD build")
    toolchains = list((args.ndk / "toolchains/llvm/prebuilt").iterdir())
    if len(toolchains) != 1 or "Pkg.Revision = 27.2.12479018" not in (args.ndk / "source.properties").read_text():
        raise ValueError("Expected pinned r27c NDK and one host toolchain")
    tools = toolchains[0]
    add("native/libc++_shared.so", tools / "sysroot/usr/lib" / ABI_CONFIGS[args.abi]["triple"] / "libc++_shared.so")
    add("licenses/NDK-NOTICE", args.ndk / "NOTICE")
    # Retain all bundled dependency licenses already checked into the application.
    licenses = ROOT / "licenses/native"
    for path in sorted(licenses.rglob("*")):
        if path.is_file():
            add("licenses/native/" + path.relative_to(licenses).as_posix(), path)
    for name, expected in dependencies["files"].items():
        if name.startswith("share/licenses/"):
            add("licenses/dependencies/" + name.removeprefix("share/licenses/"), prefix / name, expected)
    for relative in PRELOAD:
        if "jre/" + relative not in payload:
            raise ValueError("Missing preload library: " + relative)
    for required in ("native/libbluray.so", "java/libbluray-j2se-1.3.4.jar",
                     "java/libbluray-awt-j2se-1.3.4.jar", "licenses/libbluray/COPYING"):
        if required not in payload:
            raise ValueError("Missing BD-J runtime component: " + required)
    # Inspect the original ELF files, without rewriting, stripping or flattening them.
    libraries = {n: b for n, b in payload.items() if n.endswith(".so")}
    names = {Path(n).name for n in libraries}
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        for index, (name, content) in enumerate(libraries.items()):
            path = Path(tmp) / str(index)
            path.write_bytes(content)
            readelf = tools / "bin/llvm-readelf"
            verify_elf_header(subprocess.check_output([readelf, "-h", path], text=True), args.abi)
            verify_load_segments(subprocess.check_output([readelf, "-lW", path], text=True), args.abi)
            dynamic = subprocess.check_output([readelf, "-dW", path], text=True)
            needed = set(re.findall(r"\(NEEDED\).*\[(.*?)\]", dynamic))
            if needed - SYSTEM - names:
                raise ValueError("Missing dependency for " + name)
    payload["preload.list"] = ("\n".join(PRELOAD) + "\n").encode()
    payload["provenance.json"] = (json.dumps(records, sort_keys=True, indent=2) + "\n").encode()
    write_bundle(payload, args)


def write_bundle(payload, args):
    # Source archives and javac's --release symbol database are build inputs,
    # not JVM/BD-J runtime dependencies. Retain legal files and lib/modules.
    for name in DEVELOPMENT_FILES:
        payload.pop(name, None)
    # Never strip source-built inputs in place or rewrite their provenance.
    # Record the transformation, then checksum the actual shipped bytes.
    tools, = (args.ndk / "toolchains/llvm/prebuilt").iterdir()
    originals = {}
    with tempfile.TemporaryDirectory() as temporary:
        for index, (name, content) in enumerate(list(payload.items())):
            if not name.endswith(".so"):
                continue
            library = Path(temporary) / str(index)
            library.write_bytes(content)
            originals[name] = hashlib.sha256(content).hexdigest()
            subprocess.run([tools / "bin/llvm-strip", "--strip-unneeded", library], check=True)
            payload[name] = library.read_bytes()
    payload["packaging.json"] = (json.dumps({
        "schema": 1, "builder_sha256": digest(Path(__file__)),
        "operation": "llvm-strip --strip-unneeded", "original_libraries": originals,
    }, sort_keys=True, indent=2) + "\n").encode()
    manifest = {"schema": 1, "abi": args.abi, "status": "experimental-bundled",
                "files": {n: {"sha256": hashlib.sha256(b).hexdigest(), "size": len(b)}
                          for n, b in sorted(payload.items())}}
    target = args.output / "bdj" / args.abi
    if target.exists():
        previous = json.loads((target / "manifest.json").read_text())
        if (previous.get("files") == manifest["files"] and
                previous.get("status") == manifest["status"] and
                digest(target / "runtime.zip") == previous["archive_sha256"]):
            print(f"REUSE: {args.abi} unchanged staged runtime")
            return
        raise ValueError("Bundle inputs changed; use a fresh output directory")
    target.mkdir(parents=True)
    with zipfile.ZipFile(target / "runtime.zip", "w", compression=zipfile.ZIP_DEFLATED) as bundle:
        for name, content in sorted(payload.items()):
            info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            bundle.writestr(info, content)
    manifest["archive_sha256"] = digest(target / "runtime.zip")
    (target / "manifest.json").write_text(json.dumps(manifest, sort_keys=True, indent=2) + "\n")
    print(f"PASS: {args.abi}: {len(payload)} source-traced files; stripped runtime bundle staged")


def import_bundle(args):
    """Repackage a previously source-traced local image without relabeling its builders."""
    source = args.import_bundle / "bdj" / args.abi
    manifest = json.loads((source / "manifest.json").read_text())
    if manifest.get("abi") != args.abi or manifest.get("status") not in (
            "experimental-private-debug", "experimental-bundled"):
        raise ValueError("Wrong bundle ABI/status")
    if digest(source / "runtime.zip") != manifest["archive_sha256"]:
        raise ValueError("Bundle archive checksum differs")
    with zipfile.ZipFile(source / "runtime.zip") as archive:
        if len(archive.namelist()) != len(set(archive.namelist())) or set(archive.namelist()) != set(manifest["files"]):
            raise ValueError("Bundle inventory differs")
        payload = {name: archive.read(name) for name in archive.namelist()}
    for name, content in payload.items():
        expected = manifest["files"][name]
        if (len(content) != expected["size"] or hashlib.sha256(content).hexdigest() != expected["sha256"] or
                name.startswith("/") or "\\" in name or any(p in ("", ".", "..") for p in name.split("/"))):
            raise ValueError("Invalid bundle file: " + name)
    records = json.loads(payload["provenance.json"])
    for name in ("runtime", "disc", "bridge", "dependencies", "dvd"):
        record = records[name]
        expected = (json.loads((ROOT / "dependencies/bdj-runtime.lock.json").read_text())["abis"][args.abi]["source_lock_sha256"]
                    if name == "runtime" else digest(ROOT / "scripts/native" / ("menu-platform.lock.json" if name == "bridge" else "sources.lock.json")))
        if record.get("abi") != args.abi or record.get("source_lock_sha256") != expected:
            raise ValueError("Source provenance differs: " + name)
    # Unlike the frozen JVM image, the menu libraries/bridge must match today's recipe.
    for name, builder in (("disc", "build_bdj_disc.py"), ("bridge", "build_bdj_probe.py"), ("dvd", "build_dvd_menu.py")):
        if records[name]["builder_sha256"] != digest(ROOT / "scripts" / builder):
            raise ValueError("Rebuild outdated menu component: " + name)
    for name, expected in records["bridge"]["sources"].items():
        if digest(ROOT / "scripts/native/bdj" / name) != expected:
            raise ValueError("Rebuild outdated menu bridge input: " + name)
    # Preserve the original transformation record if importing a stripped bundle.
    if "packaging.json" in payload:
        payload["previous-packaging.json"] = payload.pop("packaging.json")
    write_bundle(payload, args)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--import-bundle", type=Path, help="Repackage verified local source-traced assets")
    parser.add_argument("--dvd-dir", type=Path, help="Source-traced build_dvd_menu.py output (ISO9660 support)")
    for name in ("runtime-image", "runtime-provenance", "disc-prefix", "disc-provenance",
                 "bridge-dir", "dependencies-dir", "ndk", "output"):
        parser.add_argument("--" + name, type=Path, required=name in ("ndk", "output"))
    parser.add_argument("--abi", choices=ABI_CONFIGS, required=True)
    args = parser.parse_args()
    if args.import_bundle:
        import_bundle(args)
    else:
        if not all(getattr(args, name.replace("-", "_")) for name in
                   ("runtime-image", "runtime-provenance", "disc-prefix", "disc-provenance", "bridge-dir", "dependencies-dir")):
            parser.error("Supply all source-built inputs or --import-bundle")
        package(args)


if __name__ == "__main__":
    main()
