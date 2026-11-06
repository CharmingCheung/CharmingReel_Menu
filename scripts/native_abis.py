"""Supported Android native targets for the locked mpv build and APK checks."""

import hashlib

ABI_CONFIGS = {
    "arm64-v8a": {
        "arch": "arm64", "work_dir": "vendor-local/mpv-arm64",
        "elf_class": "ELF64", "machine": "AArch64",
        "triple": "aarch64-linux-android", "page_size": 16384,
    },
    "armeabi-v7a": {
        "arch": "armv7l", "work_dir": "vendor-local/mpv-armv7",
        "elf_class": "ELF32", "machine": "ARM",
        "triple": "arm-linux-androideabi", "page_size": 4096,
    },
}


def verify_elf_header(header, abi):
    target = ABI_CONFIGS[abi]
    assert target["elf_class"] in header and target["machine"] in header, f"Wrong ABI: {abi}"


def verify_load_segments(segments, abi):
    page_size = ABI_CONFIGS[abi]["page_size"]
    loads = [line.split() for line in segments.splitlines() if line.strip().startswith("LOAD ")]
    assert loads, "No LOAD segments"
    for fields in loads:
        assert int(fields[-1], 16) >= page_size, f"ELF alignment below {page_size} bytes"
        assert int(fields[1], 16) % page_size == int(fields[2], 16) % page_size, "LOAD offset mismatch"


# Link-time JNI inputs, separate from the shared libraries packaged in the APK.
STATIC_LINK_LIBRARIES = ("libplacebo.a", "libass.a", "libfreetype.a", "libfribidi.a", "libharfbuzz.a", "libunibreak.a")


def static_link_checksums(prefix):
    return {name: hashlib.sha256((prefix / "lib" / name).read_bytes()).hexdigest()
            for name in STATIC_LINK_LIBRARIES}


def verify_static_link_inputs(prefix, manifest):
    expected = manifest.get("static_libraries", {})
    assert set(expected) == set(STATIC_LINK_LIBRARIES), "Missing static link provenance; rebuild the native prefix"
    for name, actual in static_link_checksums(prefix).items():
        assert actual == expected[name], f"Static library checksum mismatch: {name}"
