#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Validate files in a freshly built Linux package."""
import hashlib
import os
from pathlib import Path
import re

REQUIRED = {
    "ioql", "host/ioql-native-host", "host/run.sh", "libSDL3.so.0",
    "ioquakelive.x86_64", "ioquakelive-vulkan.x86_64", "opengl1x86_64.so",
    "opengl2x86_64.so", "vulkanx86_64.so", "baseq3/iobin.pk3", "baseq3/pak01.pk3",
}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def plain(path):
    require(path.is_absolute() and path.resolve() == path and not path.is_symlink(),
            f"Unexpected link or noncanonical path: {path}")
    return path


def unused(path):
    require(not os.path.lexists(path), f"Path already exists: {path}")


def digest(path):
    sha = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            sha.update(block)
    return sha.hexdigest()


def entries(folder):
    for p in folder.iterdir():
        require(not p.is_symlink() and (p.is_file() or p.is_dir()), f"Unexpected file type: {p}")
        yield p
        if p.is_dir():
            yield from entries(p)


def bundle_files(root):
    require(plain(root).is_dir(), f"Missing release directory: {root}")
    manifest = plain(root / "SHA256SUMS")
    require(manifest.is_file(), f"Missing {manifest}")
    files, expected = {}, {"SHA256SUMS"}
    for line in manifest.read_text().splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  ([^\\]+)", line)
        require(match, "Malformed SHA256SUMS entry")
        checksum, name = match.groups()
        rel = Path(name)
        require(not rel.is_absolute() and not {".git", ".."}.intersection(rel.parts) and rel.as_posix() == name
                and name not in files and name != "SHA256SUMS", f"Invalid release path: {name}")
        require(name in REQUIRED or name == "play-pp.sh" or
                re.fullmatch(r"baseq3/pp-[\w.-]+\.cfg|(?:licenses|docs)/[\w./+-]+|"
                             r"[\w.-]+\.md|(?:COPYING|LICENSE)[\w.-]*", name),
                f"Unexpected release file: {name}")
        files[name] = checksum
        expected.add(name)
        expected.update(str(parent) for parent in rel.parents if parent != Path("."))
    require(REQUIRED <= files.keys(), f"Missing release files: {sorted(REQUIRED - files.keys())}")
    actual = {str(p.relative_to(root)) for p in entries(root)}
    require(actual == expected, f"Release contents differ from manifest: {sorted(actual ^ expected)[:3]}")
    for name, checksum in files.items():
        src = root / name
        require(src.is_file() and (name not in REQUIRED or src.stat().st_size > 0)
                and digest(src) == checksum, f"Invalid release file or checksum: {name}")
    return files
