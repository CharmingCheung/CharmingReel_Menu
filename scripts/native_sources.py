#!/usr/bin/env python3
"""Resolve immutable GitHub source anchors and update their archive checksum together."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
LOCK = ROOT / "scripts/native/sources.lock.json"


def github_anchor(repository, commit):
    repository = repository.rstrip("/").removesuffix(".git")
    match = re.fullmatch(r"https://github\.com/([A-Za-z0-9][A-Za-z0-9_.-]*)/([A-Za-z0-9][A-Za-z0-9_.-]*)", repository)
    if not match or not re.fullmatch(r"[0-9a-fA-F]{40}", commit):
        raise ValueError("Use a GitHub repository URL and a full 40-character commit SHA")
    return repository, commit.lower()


def archive_url(spec):
    if "repository" in spec or "commit" in spec:
        repository, commit = github_anchor(spec["repository"], spec["commit"])
        return f"https://codeload.github.com/{repository.removeprefix('https://github.com/')}/tar.gz/{commit}"
    return spec["url"]


def archive_name(name, spec):
    # Bind the cached archive to BOTH its URL/commit and expected bytes. Editing
    # an anchor without updating its checksum must never reuse the old source.
    identity = hashlib.sha256(archive_url(spec).encode()).hexdigest()
    return f"{name}-{identity}-{spec['sha256']}.archive"
