#!/usr/bin/env python3
"""Regression tests for scanner input eligibility.

The scanner must offer only Xbox disc images (``.iso``/``.xiso``) and the
supported archive names (``.zip``/``.7z``/``.rar``, including known multipart
RAR/ZIP/7z groupings) to the picker and to ``--list``.  It must not use file
content sniffing to promote arbitrary files such as text, executables, media or
office documents, even when those files happen to start with ZIP/7z/RAR bytes.

Run directly, for example:

    python3 tests/test_scan.py --binary build/xboxunpacker \
        --mkarchive build/mkarchive
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_ui_pty as ptymod  # noqa: E402
import xdvdfs_fixture as fixture  # noqa: E402

BINARY = None
MKARCHIVE = None
TMP_ROOT = "/mnt/galaxy/temp" if os.path.isdir("/mnt/galaxy/temp") \
    else tempfile.gettempdir()


def run(*args, cwd=None):
    return subprocess.run(
        [BINARY, *args],
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=120,
    )


def mkarchive(fmt, output, members):
    args = [MKARCHIVE, fmt, output]
    for name, path in members:
        args.extend([name, path])
    proc = subprocess.run(args, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True, timeout=120)
    if proc.returncode != 0:
        raise AssertionError("mkarchive failed: %s" % proc.stderr)


class ScanTest(unittest.TestCase):
    def setUp(self):
        os.makedirs(TMP_ROOT, exist_ok=True)
        self.tmp = tempfile.mkdtemp(prefix="xu-scan-", dir=TMP_ROOT)

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def path(self, *parts):
        return os.path.join(self.tmp, *parts)

    def write(self, name, data=b"x"):
        path = self.path(name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(data)
        return path

    def list_paths(self, target):
        proc = run("--list", target)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return [line for line in proc.stdout.splitlines() if line]

    def assert_absent(self, output, names):
        for name in names:
            self.assertNotIn(name, output)

    def test_list_excludes_unsupported_extensions_and_misleading_magic(self):
        keep = self.write("Game.ISO", b"not validated at scan time")
        unsupported = [
            self.write("notes.txt", b"plain text\n"),
            self.write("readme.md", b"# docs\n"),
            self.write("tool.exe", b"MZfake executable"),
            self.write("payload.bin", b"\x00\x01\x02binary"),
            self.write("movie.mkv", b"fake video"),
            self.write("report.docx", b"PK\x03\x04office"),
            self.write("fake-zip.txt", b"PK\x03\x04zip bytes"),
            self.write("fake-7z.bin", b"7z\xbc\xaf\x27\x1c7z bytes"),
            self.write("fake-rar.exe", b"Rar!\x1a\x07\x00rar bytes"),
        ]
        # A fully valid XDVDFS image with an unsupported extension must not be
        # promoted merely because its content looks like a disc image.
        disguised_iso = self.path("disc.bin")
        fixture.build(disguised_iso, {"default.xbe": b"XBEH"})

        lines = self.list_paths(self.tmp)
        self.assertEqual(len(lines), 1, "\n".join(lines))
        self.assertIn(keep, lines[0])
        self.assertTrue(lines[0].startswith("[ISO] "), lines[0])
        self.assert_absent("\n".join(lines),
                           [os.path.basename(p) for p in unsupported] +
                           [disguised_iso])

    def test_directory_with_only_unsupported_files_finds_nothing(self):
        self.write("notes.txt", b"plain text\n")
        self.write("payload.bin", b"PK\x03\x04zip bytes")
        # An already-extracted output tree contains .xbe, media and text files;
        # none of them are scan inputs.
        self.write("out/Game/default.xbe", b"XBEH")
        self.write("out/Game/media/test.bin", b"media")
        self.write("out/Game/readme.txt", b"readme\n")
        proc = run("--list", self.tmp)
        self.assertEqual(proc.returncode, 3, proc.stderr)
        self.assertEqual(proc.stdout, "")
        self.assertIn("No Xbox ISO images", proc.stderr)

    def test_supported_extensions_are_case_insensitive(self):
        names = {
            "GAME.ISO": "[ISO] ",
            "Disc.XISO": "[ISO] ",
            "ARCHIVE.ZIP": "[ARCHIVE] ",
            "archive.7Z": "[ARCHIVE] ",
            "ARCHIVE.RAR": "[ARCHIVE] ",
            "Mixed.Part01.RaR": "[ARCHIVE] ",
        }
        self.write("Mixed.Part01.RaR", b"part one")
        self.write("Mixed.Part02.RaR", b"part two")
        for name in names:
            if name != "Mixed.Part01.RaR":
                self.write(name)
        lines = self.list_paths(self.tmp)
        text = "\n".join(lines)
        for name, kind in names.items():
            self.assertIn(name, text)
            matching = [line for line in lines if line.startswith(kind) and
                        line.split(" (", 1)[0].endswith(name)]
            self.assertEqual(len(matching), 1, (name, lines))
        # The multipart companion must be grouped, not listed on its own.
        self.assertNotIn("Mixed.Part02.RaR", text)

    def test_archives_containing_iso_are_listed_and_planned(self):
        iso = self.path("game.iso")
        fixture.build(iso, {"default.xbe": b"XBEH"})
        for fmt in ("zip", "7z"):
            archive = self.path("wrapped.%s" % fmt)
            mkarchive(fmt, archive, [("discs/game.iso", iso)])
        lines = self.list_paths(self.tmp)
        text = "\n".join(lines)
        self.assertIn("wrapped.zip", text)
        self.assertIn("wrapped.7z", text)
        self.assertEqual(sum(1 for line in lines if line.startswith("[ARCHIVE]")),
                         2, lines)

        out = self.path("out")
        proc = run("--dry-run", "-o", out, self.tmp)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("game (ISO)", proc.stdout)
        self.assertFalse(os.path.exists(out))

    def test_multipart_companions_are_grouped(self):
        # New-style RAR: only the first part is offered.
        for index in (1, 2, 3):
            self.write("set.part%d.rar" % index, b"rar volume")
        lines = self.list_paths(self.tmp)
        text = "\n".join(lines)
        self.assertIn("set.part1.rar", text)
        self.assertNotIn("set.part2.rar", text)
        self.assertNotIn("set.part3.rar", text)
        self.assertEqual(sum(1 for line in lines if "set.part" in line), 1)

        # Old-style RAR: base .rar plus .rNN/.sNN companions is one candidate.
        shutil.rmtree(self.tmp)
        os.makedirs(self.tmp)
        for name in ("old.rar", "old.r00", "old.r01", "old.s00"):
            self.write(name, b"rar volume")
        lines = self.list_paths(self.tmp)
        text = "\n".join(lines)
        self.assertIn("old.rar", text)
        for companion in ("old.r00", "old.r01", "old.s00"):
            self.assertNotIn(companion, text)
        self.assertEqual(len(lines), 1, lines)

        # Split ZIP and split 7z are detected but explicitly unusable.
        shutil.rmtree(self.tmp)
        os.makedirs(self.tmp)
        for name in ("zset.z01", "zset.z02", "zset.zip"):
            self.write(name, b"split zip")
        for name in ("s7.7z.001", "s7.7z.002"):
            self.write(name, b"split 7z")
        lines = self.list_paths(self.tmp)
        text = "\n".join(lines)
        self.assertIn("zset.z01", text)
        self.assertIn("split ZIP archives are not supported", text)
        self.assertNotIn("zset.z02", text)
        self.assertNotIn("zset.zip", text)
        self.assertIn("s7.7z.001", text)
        self.assertIn("split 7z archives are not supported", text)
        self.assertNotIn("s7.7z.002", text)
        self.assertEqual(len(lines), 2, lines)

    def test_explicit_unsupported_file_is_a_clear_error(self):
        unsupported = self.write("notes.txt", b"plain text\n")
        proc = run("--list", unsupported)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("unsupported input file", proc.stderr)
        self.assertIn(unsupported, proc.stderr)

        supported = self.write("game.iso", b"not validated at scan time")
        proc = run("--list", supported)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("[ISO] ", proc.stdout)
        self.assertIn(supported, proc.stdout)

    def test_explicit_multipart_companion_groups_with_leader(self):
        self.write("set.part1.rar", b"rar volume")
        companion = self.write("set.part2.rar", b"rar volume")
        proc = run("--list", companion)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("set.part1.rar", proc.stdout)
        self.assertNotIn("set.part2.rar", proc.stdout)

    def test_picker_shows_only_supported_inputs(self):
        ptymod.BINARY = BINARY
        ptymod.write_minimal_iso(self.path("My Game.ISO"))
        unsupported = [
            self.write("notes.txt", b"plain text\n"),
            self.write("payload.bin", b"PK\x03\x04zip bytes"),
            self.write("tool.exe", b"MZfake executable"),
        ]
        # Valid XDVDFS content under an unsupported name is still not offered.
        fixture.build(self.path("disc.bin"), {"default.xbe": b"XBEH"})
        unsupported.append(self.path("disc.bin"))

        app = ptymod.PtyApp(BINARY, self.tmp)
        self.addCleanup(app.close)
        app.expect(b"select games to extract")
        app.expect(b"My Game.ISO")
        output = app.output().decode("utf-8", "replace")
        self.assertIn("(0 of 1 selected)", output)
        self.assert_absent(output, [os.path.basename(p) for p in unsupported])

        app.send(b"q")
        self.assertEqual(app.wait(), 130, output)


def main():
    global BINARY, MKARCHIVE
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True)
    parser.add_argument("--mkarchive", required=True)
    args, rest = parser.parse_known_args()
    BINARY = os.path.abspath(args.binary)
    MKARCHIVE = os.path.abspath(args.mkarchive)
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2)


if __name__ == "__main__":
    main()
