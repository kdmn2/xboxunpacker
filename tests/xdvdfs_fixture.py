#!/usr/bin/env python3
"""Build small synthetic XDVDFS (Xbox disc) images for the test suite.

The images are intentionally tiny but follow the on-disc structures needed by
the extractor: a 2048-byte volume descriptor at base + 0x10000, a root
directory B-tree, subdirectory B-trees and sector-aligned file data.

Only the subset of the format used by xboxunpacker is produced: each directory
is one flat sorted table whose right-child pointers link entries together.
That exercises the same traversal code as a real B-tree while keeping the
fixtures straightforward to inspect.
"""

import math
import os
import struct

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
VD_OFFSET = 0x10000

# Standard XDVDFS bases handled by the extractor.
STANDARD_BASES = (0, 0x0FD90000, 0x02080000, 0x18300000)


def _round_up(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def _entry(name, sector, size, attr=0, right=0):
    raw_name = name.encode("utf-8")
    if not raw_name:
        raise ValueError("XDVDFS entry names must not be empty")
    if len(raw_name) > 255:
        raise ValueError("XDVDFS entry name is too long: %r" % (name,))
    if b"/" in raw_name or b"\\" in raw_name or b"\x00" in raw_name:
        raise ValueError("XDVDFS entry name contains an unsafe character: %r"
                         % (name,))
    raw = struct.pack("<HHIIBB", 0, right, sector, size, attr, len(raw_name))
    raw += raw_name
    raw += b"\x00" * ((4 - len(raw) % 4) % 4)
    return raw


def _serialize(entries):
    """Lay entries out in one table and link them with right-child offsets."""
    body = bytearray()
    offsets = []
    for name, sector, size, attr in entries:
        offsets.append(len(body))
        body.extend(_entry(name, sector, size, attr))
    # Patch in the right-child pointer (next sibling) once offsets are known.
    for i, off in enumerate(offsets):
        nxt = offsets[i + 1] // 4 if i + 1 < len(offsets) else 0
        if nxt > 0xFFFF:
            raise ValueError("fixture directory table is too large")
        struct.pack_into("<H", body, off + 2, nxt)
    return bytes(body)


class _Plan:
    def __init__(self, files, dirs):
        # files: dict "dir/name" -> bytes; dirs: iterable of "dir" paths.
        self.files = dict(files)
        self.dirs = self._normalize_dirs(dirs)
        self.all_dirs = [""] + self.dirs
        self.dir_sector = {}
        self.file_sector = {}
        self._tables = {}

    def _normalize_dirs(self, dirs):
        out = set()
        for d in dirs:
            d = d.strip("/")
            if not d:
                continue
            parts = d.split("/")
            for i in range(1, len(parts) + 1):
                out.add("/".join(parts[:i]))
        for path in self.files:
            parts = path.split("/")[:-1]
            for i in range(1, len(parts) + 1):
                out.add("/".join(parts[:i]))
        for d in out:
            for part in d.split("/"):
                if part in ("", ".", ".."):
                    raise ValueError("invalid fixture directory: %r" % (d,))
        return sorted(out, key=lambda p: (p.count("/"), p))

    def _split(self, path):
        if "/" in path:
            return path.rsplit("/", 1)
        return "", path

    def _children(self, parent):
        children = []
        for path in sorted(self.files):
            p, name = self._split(path)
            if p == parent:
                children.append((name, "file", path))
        for d in self.dirs:
            p, name = self._split(d)
            if p == parent:
                children.append((name, "dir", d))
        children.sort(key=lambda item: item[0].encode("utf-8"))
        # A path cannot be both a file and a directory.
        for previous, current in zip(children, children[1:]):
            if previous[0] == current[0]:
                raise ValueError("fixture has a file/directory name clash: %r"
                                 % (current[0],))
        return children

    def _placeholder_table(self, parent):
        entries = []
        for name, kind, _key in self._children(parent):
            entries.append((name, 0, 0, 0x10 if kind == "dir" else 0))
        return _serialize(entries)

    def allocate(self):
        next_sector = 33  # sector 32 holds the volume descriptor
        for d in self.all_dirs:
            table = self._placeholder_table(d)
            self.dir_sector[d] = next_sector
            next_sector += max(1, math.ceil(len(table) / SECTOR))
        for path in sorted(self.files):
            data = self.files[path]
            self.file_sector[path] = next_sector
            next_sector += max(1, math.ceil(len(data) / SECTOR))
        self.next_sector = next_sector

    def table_for(self, d):
        if d in self._tables:
            return self._tables[d]
        entries = []
        for name, kind, key in self._children(d):
            if kind == "file":
                data = self.files[key]
                entries.append((name, self.file_sector[key], len(data), 0))
            else:
                child_table = self.table_for(key)
                entries.append((name, self.dir_sector[key],
                                len(child_table), 0x10))
        # XDVDFS empty directories are a full sector of 0xFF padding, not a
        # zero-length table.  This is what real Xbox discs (and extract-xiso)
        # use, and it is the case that exposed the padding-as-entry bug.
        table = _serialize(entries) if entries else b"\xff" * SECTOR
        self._tables[d] = table
        return table

    def write(self, path, base, closing=True):
        self.allocate()
        # Build tables bottom-up so parents can record child table sizes.
        for d in sorted(self.dirs, key=lambda p: -p.count("/")):
            self.table_for(d)
        root_table = self.table_for("")
        for d, table in self._tables.items():
            capacity = max(1, math.ceil(len(self._placeholder_table(d)) /
                                       SECTOR)) * SECTOR
            if len(table) > capacity:
                raise AssertionError("directory table grew during serialization")

        total = max(self.next_sector, 34) * SECTOR
        with open(path, "wb") as f:
            f.truncate(base + total)
            vd = bytearray(SECTOR)
            vd[0:len(MAGIC)] = MAGIC
            struct.pack_into("<II", vd, 0x14, self.dir_sector[""],
                             len(root_table))
            struct.pack_into("<Q", vd, 0x1C, 0)
            if closing:
                vd[SECTOR - len(MAGIC):SECTOR] = MAGIC
            f.seek(base + VD_OFFSET)
            f.write(vd)
            for d, table in self._tables.items():
                f.seek(base + self.dir_sector[d] * SECTOR)
                f.write(table)
            for rel, data in self.files.items():
                f.seek(base + self.file_sector[rel] * SECTOR)
                f.write(data)


def build(path, files, base=0, dirs=None, closing=True):
    """Create an image at path. files maps slash-separated relative paths."""
    if base < 0:
        raise ValueError("base must not be negative")
    plan = _Plan(files, dirs if dirs is not None else ())
    plan.write(path, base, closing)
    return path


def sample_files():
    return {
        "default.xbe": b"XBEH" + b"\x00" * 60,
        "media/test.bin": b"hello xbox\n\x00\x01\x02\x03",
        "media/nested/readme.txt": b"nested file contents\n",
        "empty.dat": b"",
    }


def write_patched(path, base, offset, data):
    """Overwrite bytes at base + offset of an existing fixture image."""
    with open(path, "r+b") as f:
        f.seek(base + offset)
        f.write(data)