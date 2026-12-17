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


def patch_bdj_graphics_accel(source):
    """Accelerate BDGraphicsBase pixel loops in native C for interpreter-mode JVMs."""
    def replace(path, old, new):
        body = path.read_text()
        if body.count(old) != 1:
            raise ValueError("Unexpected BDGraphicsBase acceleration contract: " + path.name)
        path.write_text(body.replace(old, new))

    accel = ROOT / "scripts/native/bdj/bdj_graphics_accel.inc"
    bdgraphics_c = source / "src/libbluray/bdj/native/java_awt_BDGraphics.c"
    replace(
        bdgraphics_c,
        '#pragma GCC diagnostic ignored "-Wunused-parameter"',
        '#pragma GCC diagnostic ignored "-Wunused-parameter"\n#pragma GCC diagnostic ignored "-Wunused-function"',
    )
    replace(
        bdgraphics_c,
        """#define CC (char*)(uintptr_t)  /* cast a literal from (const char*) */
#define VC (void*)(uintptr_t)  /* cast function pointer to void* */

BD_PRIVATE CPP_EXTERN const JNINativeMethod
Java_java_awt_BDGraphics_methods[] =
{ /* AUTOMATICALLY GENERATED */
    {
        CC("drawStringN"),
        CC("(JLjava/lang/String;III)V"),
        VC(Java_java_awt_BDGraphics_drawStringN),
    },
};""",
        accel.read_text() + """
#define CC (char*)(uintptr_t)  /* cast a literal from (const char*) */
#define VC (void*)(uintptr_t)  /* cast function pointer to void* */

BD_PRIVATE CPP_EXTERN const JNINativeMethod
Java_java_awt_BDGraphics_methods[] =
{
    {
        CC("fillRectN"),
        CC("([IIIIIIIIIFZI)V"),
        VC(Java_java_awt_BDGraphics_fillRectN),
    },
    {
        CC("blitRectN"),
        CC("([IIIIIIIIIII[IIIIZZIFZI)Z"),
        VC(Java_java_awt_BDGraphics_blitRectN),
    },
    {
        CC("blitScaleBilinearN"),
        CC("([IIIIIIIIIII[IIIIIZZIFZI)Z"),
        VC(Java_java_awt_BDGraphics_blitScaleBilinearN),
    },
    {
        CC("drawStringAccelN"),
        CC("(JLjava/lang/String;III[IIIIIIIIFZI[I)Z"),
        VC(Java_java_awt_BDGraphics_drawStringAccelN),
    },
};""",
    )

    bdgraphics_java = source / "src/libbluray/bdj/java/java/awt/BDGraphicsBase.java"
    replace(
        bdgraphics_java,
        """    private void drawGlyph(int[] rgbArray, int x0, int y0, int w, int h) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                drawPoint(x + x0, y + y0, rgbArray[y * w + x]);
    }""",
        """    private void drawGlyph(int[] rgbArray, int x0, int y0, int w, int h) {
        if (backBuffer != null && rgbArray != null && w > 0 && h > 0) {
            int dx = x0 + originX;
            int dy = y0 + originY;
            Rectangle rect = actualClip.intersection(new Rectangle(dx, dy, w, h));
            if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0) {
                return;
            }
            if (blitRectN(backBuffer, width, height, dx, dy, w, h,
                          actualClip.x, actualClip.y, actualClip.width, actualClip.height,
                          rgbArray, w, 0, 0, false, false,
                          composite.getRule(), composite.getAlpha(),
                          xorColor != null, xorColor != null ? xorColor.getRGB() : 0)) {
                dirty.add(rect);
                return;
            }
        }
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                drawPoint(x + x0, y + y0, rgbArray[y * w + x]);
    }""",
    )
    replace(
        bdgraphics_java,
        """    public void fillRect(int x, int y, int w, int h) {
        x += originX;
        y += originY;
        Rectangle rect = new Rectangle(x, y, w, h);
        rect = actualClip.intersection(rect);
        x = rect.x;
        y = rect.y;
        w = rect.width;
        h = rect.height;
        int rgb = foreground.getRGB();
        for (int Y = y; Y < (y + h); Y++)
            drawSpanN(x, Y, w, rgb);
    }""",
        """    public void fillRect(int x, int y, int w, int h) {
        x += originX;
        y += originY;
        Rectangle rect = new Rectangle(x, y, w, h);
        rect = actualClip.intersection(rect);
        if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 || backBuffer == null) {
            return;
        }
        fillRectN(backBuffer, width, height, rect.x, rect.y, rect.width, rect.height,
                  foreground.getRGB(), composite.getRule(), composite.getAlpha(),
                  xorColor != null, xorColor != null ? xorColor.getRGB() : 0);
        dirty.add(rect);
    }""",
    )
    replace(
        bdgraphics_java,
        """        // draw sub image
        for (int i = 0; i < h; i++) {
            drawSpanN(x + dx, y + i + dy, w, subImage, w * i, false);
        }""",
        """        // draw sub image
        Rectangle dstRect = actualClip.intersection(new Rectangle(x + dx, y + dy, w, h));
        if (dstRect.width > 0 && dstRect.height > 0 && dstRect.x >= 0 && dstRect.y >= 0 &&
            blitRectN(backBuffer, width, height, x + dx, y + dy, w, h,
                      actualClip.x, actualClip.y, actualClip.width, actualClip.height,
                      subImage, w, 0, 0, false, false,
                      composite.getRule(), composite.getAlpha(),
                      xorColor != null, xorColor != null ? xorColor.getRGB() : 0)) {
            dirty.add(dstRect);
        } else {
            for (int i = 0; i < h; i++) {
                drawSpanN(x + dx, y + i + dy, w, subImage, w * i, false);
            }
        }""",
    )
    replace(
        bdgraphics_java,
        """    protected native void drawStringN(long ftFace, String string, int x, int y, int rgb);""",
        """    private native void fillRectN(int[] dst, int dstWidth, int dstHeight,
                                  int x, int y, int w, int h, int rgb,
                                  int rule, float alpha, boolean xorMode, int xorRgb);
    private native boolean blitRectN(int[] dst, int dstWidth, int dstHeight,
                                     int dx, int dy, int w, int h,
                                     int clipX, int clipY, int clipW, int clipH,
                                     int[] src, int srcStride, int srcX, int srcY,
                                     boolean flipX, boolean flipY,
                                     int rule, float alpha, boolean xorMode, int xorRgb);
    private native boolean blitScaleBilinearN(int[] dst, int dstWidth, int dstHeight,
                                              int dx, int dy, int dw, int dh,
                                              int clipX, int clipY, int clipW, int clipH,
                                              int[] src, int srcOffset, int srcStride,
                                              int sw, int sh,
                                              boolean flipX, boolean flipY,
                                              int rule, float alpha, boolean xorMode, int xorRgb);
    private native boolean drawStringAccelN(long ftFace, String string, int x, int y, int rgb,
                                            int[] dst, int dstWidth, int dstHeight,
                                            int clipX, int clipY, int clipW, int clipH,
                                            int rule, float alpha, boolean xorMode, int xorRgb,
                                            int[] dirtyOut);

    protected void drawStringN(long ftFace, String string, int x, int y, int rgb) {
        if (backBuffer == null || string == null || string.length() == 0) {
            return;
        }
        int[] dirtyOut = new int[4];
        if (drawStringAccelN(ftFace, string, x + originX, y + originY, rgb,
                             backBuffer, width, height,
                             actualClip.x, actualClip.y, actualClip.width, actualClip.height,
                             composite.getRule(), composite.getAlpha(),
                             xorColor != null, xorColor != null ? xorColor.getRGB() : 0,
                             dirtyOut)) {
            dirty.add(new Rectangle(dirtyOut[0], dirtyOut[1], dirtyOut[2], dirtyOut[3]));
        }
    }""",
    )
    replace(
        bdgraphics_java,
        """        // draw background colour
        for (int i = 0; i < dh && bg != null; i++) {
            drawSpan(dx, dy + i, dw, bgColor);
        }

        // resize if needed
        if (dw != sw || dh != sh) {
            drawResizeBilinear(rgbArray, (sy * stride) + sx, stride, sw, sh,
                               dx, dy, dw, dh, flipX, flipY);
            return true;
        }

        // draw actual colour array
        if (flipY) {
            for (int i = 0; i < dh; i++) {
                drawSpan(dx, dy + dh - 1 - i, dw, rgbArray, (stride * (i + sy)) + sx, flipX);
            }
        } else {
            for (int i = 0; i < dh; i++) {
                drawSpan(dx, dy + i, dw, rgbArray, (stride * (i + sy)) + sx, flipX);
            }
        }""",
        """        // draw background colour
        if (bg != null && backBuffer != null) {
            Rectangle bgRect = actualClip.intersection(new Rectangle(dx + originX, dy + originY, dw, dh));
            if (bgRect.width > 0 && bgRect.height > 0 && bgRect.x >= 0 && bgRect.y >= 0) {
                fillRectN(backBuffer, width, height, bgRect.x, bgRect.y, bgRect.width, bgRect.height,
                          bgColor, composite.getRule(), composite.getAlpha(),
                          xorColor != null, xorColor != null ? xorColor.getRGB() : 0);
                dirty.add(bgRect);
            }
        }

        // resize if needed
        if (dw != sw || dh != sh) {
            drawResizeBilinear(rgbArray, (sy * stride) + sx, stride, sw, sh,
                               dx, dy, dw, dh, flipX, flipY);
            return true;
        }

        // draw actual colour array
        if (backBuffer != null && rgbArray != null) {
            int dstX = dx + originX;
            int dstY = dy + originY;
            Rectangle dstRect = actualClip.intersection(new Rectangle(dstX, dstY, dw, dh));
            if (dstRect.width <= 0 || dstRect.height <= 0 || dstRect.x < 0 || dstRect.y < 0) {
                return true;
            }
            if (blitRectN(backBuffer, width, height, dstX, dstY, dw, dh,
                          actualClip.x, actualClip.y, actualClip.width, actualClip.height,
                          rgbArray, stride, sx, sy, flipX, flipY,
                          composite.getRule(), composite.getAlpha(),
                          xorColor != null, xorColor != null ? xorColor.getRGB() : 0)) {
                dirty.add(dstRect);
                return true;
            }
        }
        if (flipY) {
            for (int i = 0; i < dh; i++) {
                drawSpan(dx, dy + dh - 1 - i, dw, rgbArray, (stride * (i + sy)) + sx, flipX);
            }
        } else {
            for (int i = 0; i < dh; i++) {
                drawSpan(dx, dy + i, dw, rgbArray, (stride * (i + sy)) + sx, flipX);
            }
        }""",
    )
    replace(
        bdgraphics_java,
        """    private void drawResizeBilinear(int[] pixels, int offset, int scansize, int sw, int sh,
                                    int dx, int dy, int dw, int dh, boolean flipX, boolean flipY) {

        if (sh == 1) {""",
        """    private void drawResizeBilinear(int[] pixels, int offset, int scansize, int sw, int sh,
                                    int dx, int dy, int dw, int dh, boolean flipX, boolean flipY) {

        if (backBuffer != null && pixels != null && dw > 0 && dh > 0 && sw > 0 && sh > 0) {
            int dstX = dx + originX;
            int dstY = dy + originY;
            Rectangle dstRect = actualClip.intersection(new Rectangle(dstX, dstY, dw, dh));
            if (dstRect.width <= 0 || dstRect.height <= 0 || dstRect.x < 0 || dstRect.y < 0) {
                return;
            }
            if (blitScaleBilinearN(backBuffer, width, height, dstX, dstY, dw, dh,
                                   actualClip.x, actualClip.y, actualClip.width, actualClip.height,
                                   pixels, offset, scansize, sw, sh, flipX, flipY,
                                   composite.getRule(), composite.getAlpha(),
                                   xorColor != null, xorColor != null ? xorColor.getRGB() : 0)) {
                dirty.add(dstRect);
                return;
            }
        }

        if (sh == 1) {""",
    )
    return accel, bdgraphics_c, bdgraphics_java


def patch_bdj_uhd_video_size(source):
    """Map UHD 2160p (0x08) in StreamInfo and guard null dimensions in VideoControl."""
    def replace(path, old, new):
        body = path.read_text()
        if body.count(old) != 1:
            raise ValueError("Unexpected BD-J UHD video size contract: " + path.name)
        path.write_text(body.replace(old, new))

    stream_info = source / "src/libbluray/bdj/java/org/videolan/StreamInfo.java"
    replace(
        stream_info,
        """        case (byte)0x04:
        case (byte)0x06:
            width = 1920;
            height = 1080;
            break;
        default:
                return null;""",
        """        case (byte)0x04:
        case (byte)0x06:
            width = 1920;
            height = 1080;
            break;
        case (byte)0x08:
            width = 3840;
            height = 2160;
            break;
        default:
                return null;""",
    )

    video_control = source / "src/libbluray/bdj/java/org/videolan/media/content/playlist/VideoControl.java"
    replace(
        video_control,
        """    public Dimension getInputVideoSize() {
        StreamInfo stream = getCurrentStream();
        if (stream == null)
            return new Dimension(0, 0);
        return stream.getVideoSize();
    }""",
        """    public Dimension getInputVideoSize() {
        StreamInfo stream = getCurrentStream();
        if (stream == null)
            return new Dimension(0, 0);
        Dimension size = stream.getVideoSize();
        return size != null ? size : new Dimension(0, 0);
    }""",
    )
    return stream_info, video_control


def patch_bdj_jvm_options(bdj):
    """Add Android cache tmpdir and C1-only JIT options to libbluray's JVM launcher."""
    body = bdj.read_text()
    tmpdir_before = '    option[n++].optionString = str_dup   ("-Djava.awt.headless=false");\n'
    tmpdir_after = tmpdir_before + '''#ifdef __ANDROID__
    /* The session owner supplies an account/disc-scoped cache directory. */
    if (cfg->cache_root) {
        option[n++].optionString = str_printf("-Djava.io.tmpdir=%s", cfg->cache_root);
    }
#endif
'''
    if body.count(tmpdir_before) != 1:
        raise ValueError("Unexpected BD-J JVM option contract")
    body = body.replace(tmpdir_before, tmpdir_after)

    jit_before = '''    if (getenv("BDJ_JVM_DISABLE_JIT")) {
        BD_DEBUG(DBG_CRIT | DBG_BDJ, "Disabling BD-J JIT\\n");
        option[n++].optionString = str_dup("-Xint");
    }
'''
    jit_after = jit_before + '''#ifdef __ANDROID__
    else if (getenv("BDJ_JVM_C1_ONLY")) {
        BD_DEBUG(DBG_BDJ, "Enabling BD-J C1-only JIT\\n");
        option[n++].optionString = str_dup("-XX:TieredStopAtLevel=1");
        option[n++].optionString = str_dup("-XX:ReservedCodeCacheSize=32m");
        option[n++].optionString = str_dup("-XX:CICompilerCount=2");
    }
#endif
'''
    if body.count(jit_before) != 1:
        raise ValueError("Unexpected BD-J JIT option contract")
    bdj.write_text(body.replace(jit_before, jit_after))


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
    try:
        patch_bdj_jvm_options(bdj)
    except ValueError as error:
        raise SystemExit(str(error))
    bluray = source / "src/libbluray/bluray.c"
    header = source / "src/libbluray/bluray.h"
    extension = ROOT / "scripts/native/bdj/checked_stream.inc"
    declaration = "void bd_select_stream(BLURAY *bd, uint32_t stream_type, uint32_t stream_id, uint32_t enable_flag);"
    if header.read_text().count(declaration) != 1:
        raise SystemExit("Unexpected libbluray stream selection contract")
    header.write_text(header.read_text().replace(declaration, declaration + "\n\n/* Client extensions: atomic UO checks and navigation. */\nint bd_select_stream_checked(BLURAY *, uint32_t, uint32_t, uint32_t);\nint bd_menu_seekable(BLURAY *);\nint bd_seek_time_checked(BLURAY *, uint64_t);"))
    bluray.write_text(bluray.read_text() + "\n" + extension.read_text())
    patch_pg_dispatch(source)
    stream_info, video_control = patch_bdj_uhd_video_size(source)
    graphics_accel, bdgraphics_c, bdgraphics_java = patch_bdj_graphics_accel(source)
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
                "graphics_accel_sha256": digest(graphics_accel),
                "bdgraphics_c_sha256": digest(bdgraphics_c),
                "bdgraphics_java_sha256": digest(bdgraphics_java),
                "stream_info_sha256": digest(stream_info),
                "video_control_sha256": digest(video_control),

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
