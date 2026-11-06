#!/usr/bin/env python3
"""Build the locked libbluray BD-J native/JAR pair separately from production mpv."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess

from runtime_common import ABIS, ROOT, digest, extract
from native_abis import verify_elf_header, verify_load_segments, verify_static_link_inputs


def patch_pg_dispatch(source):
    """Use the selected STN coding type instead of a legacy PID range for PG."""
    def replace(path, old, new):
        body = path.read_text()
        if body.count(old) != 1:
            raise ValueError("Unexpected typed PG dispatch contract: " + path.name)
        path.write_text(body.replace(old, new))

    controller = source / "src/libbluray/decoders/graphics_controller.c"
    header = source / "src/libbluray/decoders/graphics_controller.h"
    body = controller.read_text()
    start = body.index("    else if (IS_HDMV_PID_PG(pid)) {")
    end = body.index("    else if (IS_HDMV_PID_TEXTST(pid)) {", start)
    branch = body[start:end]
    # Keep the upstream PG implementation, but give the STN-aware caller an
    # explicit entry point. Legacy IG/TextST/PID dispatch retains its behavior.
    inner = branch[branch.index("        /* PG stream */"):branch.rindex("    }")]
    inner = "\n".join(line[4:] if line.startswith("    ") else line for line in inner.splitlines())
    signature = "int gc_decode_pg_ts(GRAPHICS_CONTROLLER *gc, uint16_t pid, uint8_t *block, unsigned num_blocks, int64_t stc)"
    function = signature + "\n{\n    if (!gc) return -1;\n" + inner + "\n}\n\n"
    anchor = "int gc_decode_ts(GRAPHICS_CONTROLLER *gc, uint16_t pid, uint8_t *block, unsigned num_blocks, int64_t stc)"
    replace(controller, anchor, function + anchor)
    replace(controller, branch, "    else if (IS_HDMV_PID_PG(pid)) {\n        return gc_decode_pg_ts(gc, pid, block, num_blocks, stc);\n    }\n\n")
    replace(header, "BD_PRIVATE int                  gc_decode_ts(",
            "/* STN-validated PGS; PID values do not determine the codec. */\nBD_PRIVATE " + signature + ";\n\nBD_PRIVATE int                  gc_decode_ts(")

    bluray = source / "src/libbluray/bluray.c"
    replace(bluray, "unsigned *sub_clip_idx, uint8_t *char_code)",
            "unsigned *sub_clip_idx, uint8_t *char_code, uint8_t *coding_type)")
    replace(bluray, "        *pid = stn->pg[pg_stream].pid;",
            "        *pid = stn->pg[pg_stream].pid;\n        if (coding_type) *coding_type = stn->pg[pg_stream].coding_type;")
    replace(bluray, "    uint16_t pg_pid     = 0;", "    uint16_t pg_pid     = 0;\n    uint8_t pg_coding    = 0;")
    replace(bluray, "_find_pg_stream(bd, &pg_pid, &pg_subpath, &pg_subclip, NULL);",
            "_find_pg_stream(bd, &pg_pid, &pg_subpath, &pg_subclip, NULL, &pg_coding);")
    replace(bluray, "_find_pg_stream(bd, &textst_pid, &textst_subpath, &textst_subclip, &char_code);",
            "_find_pg_stream(bd, &textst_pid, &textst_subpath, &textst_subclip, &char_code, NULL);")
    replace(bluray, "    if (pg_subpath < 0) {", "    if (pg_subpath < 0 && pg_coding == BLURAY_STREAM_TYPE_SUB_PG) {")
    replace(bluray, "gc_decode_ts(bd->graphics_controller, st->pg_pid, bd->int_buf, 1, -1)",
            "gc_decode_pg_ts(bd->graphics_controller, st->pg_pid, bd->int_buf, 1, -1)")


def verified_prefix(work, ndk, abi, lock):
    manifest = json.loads((work / "provenance.json").read_text())
    if (manifest.get("source_lock_sha256") != digest(lock) or manifest.get("abi") != abi
            or manifest.get("ndk") != "27.2.12479018"
            or "Pkg.Revision = 27.2.12479018" not in (ndk / "source.properties").read_text()):
        raise ValueError("Menu dependency provenance mismatch")
    prefix = work.resolve() / "prefix"
    for name, expected in manifest["files"].items():
        path = prefix / name
        if not path.resolve().is_relative_to(prefix) or digest(path) != expected:
            raise ValueError("Menu dependency inventory mismatch")
    if not (prefix / "lib/libfreetype.a").is_file() or not (prefix / "lib/libudfread.so").is_file():
        raise ValueError("Missing menu link dependencies")
    return prefix


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--boot-jdk", type=Path, required=True)
    parser.add_argument("--dependencies-dir", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--abi", choices=ABIS, default="arm64-v8a")
    args = parser.parse_args()
    lock = ROOT / "scripts/native/sources.lock.json"
    spec = json.loads(lock.read_text())["sources"]["libbluray"]
    if digest(args.archive) != spec["sha256"]:
        raise SystemExit("libbluray source checksum mismatch")
    if args.work_dir.exists():
        raise SystemExit("Use a fresh work directory; existing sources are never cleaned")
    prefix = verified_prefix(args.dependencies_dir, args.ndk.resolve(), args.abi, lock)
    work = args.work_dir.resolve()
    work.mkdir(parents=True)
    source, output = work / "source", work / "prefix"
    extract(args.archive, source)
    # Android packages a single .so basename, without GNU libtool version suffixes.
    makefile = source / "Makefile.in"
    before = makefile.read_text()
    old = "-version-info $(LT_VERSION_INFO)"
    if before.count(old) != 1:
        raise SystemExit("Unexpected libbluray libtool SONAME contract")
    makefile.write_text(before.replace(old, "-avoid-version"))
    bdj = source / "src/libbluray/bdj/bdj.c"
    body = bdj.read_text()
    before = '    option[n++].optionString = str_dup   ("-Djava.awt.headless=false");\n'
    after = before + '''#ifdef __ANDROID__
    /* The session owner supplies an account/disc-scoped cache directory. */
    if (cfg->cache_root) {
        option[n++].optionString = str_printf("-Djava.io.tmpdir=%s", cfg->cache_root);
    }
#endif
'''
    if body.count(before) != 1:
        raise SystemExit("Unexpected BD-J JVM option contract")
    bdj.write_text(body.replace(before, after))
    bluray = source / "src/libbluray/bluray.c"
    header = source / "src/libbluray/bluray.h"
    extension = ROOT / "scripts/native/bdj/checked_stream.inc"
    declaration = "void bd_select_stream(BLURAY *bd, uint32_t stream_type, uint32_t stream_id, uint32_t enable_flag);"
    if header.read_text().count(declaration) != 1:
        raise SystemExit("Unexpected libbluray stream selection contract")
    header.write_text(header.read_text().replace(declaration, declaration + "\n\n/* Client extensions: atomic UO checks and navigation. */\nint bd_select_stream_checked(BLURAY *, uint32_t, uint32_t, uint32_t);\nint bd_menu_seekable(BLURAY *);\nint bd_seek_time_checked(BLURAY *, uint64_t);"))
    bluray.write_text(bluray.read_text() + "\n" + extension.read_text())
    patch_pg_dispatch(source)
    toolchain = args.ndk.resolve() / "toolchains/llvm/prebuilt/linux-x86_64"
    triple, _ = ABIS[args.abi]
    target = "arm-linux-androideabi" if args.abi == "armeabi-v7a" else triple
    env = dict(os.environ, CC=str(toolchain / f"bin/{triple}24-clang"),
               AR=str(toolchain / "bin/llvm-ar"), RANLIB=str(toolchain / "bin/llvm-ranlib"),
               STRIP=str(toolchain / "bin/llvm-strip"), CFLAGS="-fPIC -O2",
               LDFLAGS="-Wl,-z,max-page-size=16384", JAVA_HOME=str(args.boot_jdk.resolve()),
               JDK_HOME=str(args.boot_jdk.resolve()),
               LIBUDFREAD_CFLAGS=f"-I{prefix}/include", LIBUDFREAD_LIBS=f"-L{prefix}/lib -ludfread",
               FT2_CFLAGS=f"-I{prefix}/include/freetype2", FT2_LIBS=f"{prefix}/lib/libfreetype.a -lz")
    command = ["bash", "configure", "--host=" + target, "--prefix=" + str(output),
               "--enable-shared", "--disable-static", "--disable-examples", "--without-libxml2",
               "--without-fontconfig", "--with-bdj-type=j2se"]
    manifest = {"status": "building", "abi": args.abi, "source_lock_sha256": digest(lock),
                "builder_sha256": digest(Path(__file__)), "source_sha256": spec["sha256"],
                "makefile_sha256": digest(makefile), "bdj_sha256": digest(bdj), "configure": command,
                "stream_extension_sha256": digest(extension), "bluray_sha256": digest(bluray),
                "bluray_header_sha256": digest(header),
                "graphics_controller_sha256": digest(source / "src/libbluray/decoders/graphics_controller.c"),
                "graphics_controller_header_sha256": digest(source / "src/libbluray/decoders/graphics_controller.h"),

                "dependencies_provenance_sha256": digest(args.dependencies_dir / "provenance.json")}
    (work / "provenance.json").write_text(json.dumps(manifest, indent=2) + "\n")
    subprocess.run(command, cwd=source, env=env, check=True)
    subprocess.run(["make", "-j2"], cwd=source, env=env, check=True)
    subprocess.run(["make", "install"], cwd=source, env=env, check=True)
    licenses = output / "share/licenses/libbluray"
    licenses.mkdir(parents=True)
    shutil.copy2(source / "COPYING", licenses / "COPYING")
    jars = list((output / "share/java").glob("*.jar"))
    if len(jars) != 2 or not (output / "lib/libbluray.so").is_file():
        raise SystemExit("Expected BD-J native library plus runtime and AWT JARs")
    manifest.update(status="built-unverified", files={str(p.relative_to(output)): digest(p)
                                                    for p in output.rglob("*") if p.is_file()})
    (work / "provenance.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print("BD-J libbluray native/JAR pair built; Android loading and Xlet/ARGB callbacks are not yet verified.")


if __name__ == "__main__":
    main()
