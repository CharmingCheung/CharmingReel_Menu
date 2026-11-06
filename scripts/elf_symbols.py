#!/usr/bin/env python3
"""Verify experimental Android JRE provenance, ABI, ELF alignment and dependencies."""
import argparse
import json
from pathlib import Path
import re
import subprocess

from runtime_common import ABIS, LOCK, ROOT, digest
from native_abis import verify_elf_header, verify_load_segments, ABI_CONFIGS

SYSTEM = {"libc.so", "libm.so", "libdl.so", "liblog.so", "libz.so", "libandroid.so"}


def symbols(readelf, path):
    defined, required = set(), set()
    for line in subprocess.check_output([readelf, "--dyn-syms", "-W", path], text=True).splitlines():
        fields = line.split()
        if len(fields) < 8 or not fields[0].endswith(":") or not fields[0][:-1].isdigit():
            continue
        _, _, _, _, binding, visibility, section, name = fields[:8]
        name = name.split("@", 1)[0]
        if visibility not in ("DEFAULT", "PROTECTED"):
            continue
        if section == "UND" and binding == "GLOBAL":
            required.add(name)
        elif section != "UND" and binding in ("GLOBAL", "WEAK", "UNIQUE"):
            defined.add(name)
    return defined, required
