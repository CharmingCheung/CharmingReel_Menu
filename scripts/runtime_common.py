"""Shared file and Android ABI helpers; JVM compilation lives in CharmingReel_Menu_BD_J."""
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "scripts/native/menu-platform.lock.json"
ABIS = {"arm64-v8a": ("aarch64-linux-android", "aarch64"),
        "armeabi-v7a": ("armv7a-linux-androideabi", "arm")}


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def extract(archive, target):
    target.mkdir()
    with tarfile.open(archive) as source:
        members = source.getmembers()
        if len({m.name.split("/")[0] for m in members}) != 1:
            raise ValueError("Expected one archive root")
        for member in members:
            member.name = member.name.partition("/")[2]
            if member.name:
                source.extract(member, target, filter="data")
