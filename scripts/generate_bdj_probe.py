#!/usr/bin/env python3
"""Generate an original, silent BD-J test directory, not a real media fixture.

The intentionally small fixture has a first-play Xlet and no movie stream. It
tests libbluray Xlet loading, ARGB callbacks and navigation input only. The
encoding follows the pinned libbluray index/BDJO parser contracts; it is not
evidence of compatibility with commercial discs or a full format conformance
suite. No third-party artwork, Java application or real title is copied.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import subprocess
import zipfile

ROOT = Path(__file__).resolve().parents[1]
CLASS = "app.charmingreel.bdj.probe.SyntheticMenuXlet"


def sized(value):
    return struct.pack(">I", len(value)) + value


def app_string(value):
    value = value.encode("ascii")
    if len(value) > 255:
        raise ValueError("BDJO application string too long")
    return bytes([len(value)]) + value + (b"\0" if len(value) % 2 == 0 else b"")


def index():
    # BD-J interactive object, title number 00000; first play/top menu/title.
    item = struct.pack(">IH", 2 << 30, 3 << 14) + b"00000\0"
    body = item + item + struct.pack(">H", 1) + item
    header = b"INDX0200" + struct.pack(">II", 80, 0) + bytes(24)
    app_info = sized(bytes([0, 0x61]) + bytes(32))
    return header + app_info + bytes(2) + sized(body)


def bdjo():
    terminal = sized(b"*****" + bytes([0x10]) + bytes(4))
    cache = sized(bytes([1, 0, 1]) + b"00000*.*" + bytes(3))
    playlists = sized(struct.pack(">I", 1 << 20))  # no movie playlist
    profile = struct.pack(">H", 0x1000) + struct.pack(">HBBBB", 1, 1, 0, 0, 0)
    descriptor = (profile + bytes([128, 0x30]) + bytes(2) + app_string("") + bytes(2)
                  + app_string("00000") + app_string("") + app_string(CLASS) + bytes(2))
    # Application descriptor tag/length and reserved bytes precede its body.
    application = struct.pack(">BBIH", 1, 0x10, 1, 1) + struct.pack(">IIH", 0, len(descriptor), 0) + descriptor
    applications = sized(bytes([1, 0]) + application)
    keys = bytes(4)
    files = struct.pack(">H", 1) + b"."
    sections = [terminal, cache, playlists, applications, keys, files]
    addresses = []
    position = 48
    for section in sections:
        addresses.append(position)
        position += len(section)
    return b"BDJO0200" + struct.pack(">6I", *addresses) + bytes(16) + b"".join(sections)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--javac", type=Path, required=True)
    parser.add_argument("--libbluray-jar", type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        raise SystemExit("Use a fresh synthetic fixture directory")
    classes = output / "classes"
    classes.mkdir(parents=True)
    subprocess.run([str(args.javac), "--release", "8", "-classpath", str(args.libbluray_jar.resolve()),
                    "-d", str(classes), str(ROOT / "scripts/native/bdj/SyntheticMenuXlet.java")], check=True)
    disc = output / "disc"
    bdmv = disc / "BDMV"
    for name in ("BDJO", "JAR", "PLAYLIST", "CLIPINF", "STREAM", "AUXDATA", "BACKUP"):
        (bdmv / name).mkdir(parents=True, exist_ok=True)
    (bdmv / "index.bdmv").write_bytes(index())
    (bdmv / "BDJO/00000.bdjo").write_bytes(bdjo())
    with zipfile.ZipFile(bdmv / "JAR/00000.jar", "w", compression=zipfile.ZIP_DEFLATED) as jar:
        for path in sorted(classes.rglob("*.class")):
            info = zipfile.ZipInfo(path.relative_to(classes).as_posix(), (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            jar.writestr(info, path.read_bytes())
    certificate = disc / "CERTIFICATE"
    certificate.mkdir()
    identity = hashlib.sha256((bdmv / "JAR/00000.jar").read_bytes()).digest()[:16]
    (certificate / "id.bdmv").write_bytes(
        b"BDID0200" + struct.pack(">II", 40, 0) + bytes(24) + struct.pack(">I", 1) + identity)
    print("Original silent BD-J fixture generated; no movie playback or real-disc compatibility is implied.")


if __name__ == "__main__":
    main()
