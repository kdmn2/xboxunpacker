#!/usr/bin/env python3
"""Integration tests for the xboxunpacker command-line interface.

Each test builds tiny synthetic XDVDFS images and archives with the bundled
helpers, runs the real binary, and inspects the resulting tree.  No external
archiver is required.
"""

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xdvdfs_fixture as fixture  # noqa: E402

BINARY = None
MKARCHIVE = None
TMP_ROOT = os.environ.get("XU_TEST_TMP_ROOT", "/tmp/opencode")
# CIFS mounts such as /mnt/galaxy/temp do not support symlinks, so the one
# symlink-specific test always uses a small local disposable directory.
LOCAL_TMP_ROOT = "/tmp/opencode"

# Shorten the progress throttle so intermediate ticks are observable without
# making the test wait for real time to pass.
PROGRESS_ENV = {"XU_PROGRESS_INTERVAL_MS": "0"}


def run(*args, cwd=None, env=None):
    run_env = os.environ.copy()
    if env:
        run_env.update(env)
    proc = subprocess.run(
        [BINARY, *args],
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=120,
        env=run_env,
    )
    return proc


def mkarchive(fmt, output, members):
    """members: list of (member_path, source_file)."""
    args = [MKARCHIVE, fmt, output]
    for name, path in members:
        args.extend([name, path])
    proc = subprocess.run(args, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, text=True, timeout=120)
    if proc.returncode != 0:
        raise AssertionError("mkarchive failed: %s" % proc.stderr)


def tree_files(root):
    out = {}
    for dirpath, _dirnames, filenames in os.walk(root):
        for name in filenames:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root)
            with open(full, "rb") as handle:
                out[rel] = handle.read()
    return out


def find_entry(image, base, sector, size, name):
    """Find a record in one XDVDFS directory table (fixture traversal)."""
    with open(image, "rb") as handle:
        handle.seek(base + sector * fixture.SECTOR)
        table = handle.read(size)
    offset = 0
    seen = set()
    while offset + 14 <= len(table) and offset not in seen:
        seen.add(offset)
        _left, right, entry_sector, entry_size, _attr, nlen = (
            struct.unpack_from("<HHIIBB", table, offset))
        if offset + 14 + nlen > len(table):
            break
        if table[offset + 14:offset + 14 + nlen] == name.encode():
            return entry_sector, entry_size, offset
        if right in (0, 0xFFFF):
            break
        offset = right * 4
    raise AssertionError("directory entry %r not found" % (name,))


def root_entry(image, base, name):
    with open(image, "rb") as handle:
        handle.seek(base + fixture.VD_OFFSET)
        vd = handle.read(fixture.SECTOR)
    root_sector, root_size = struct.unpack_from("<II", vd, 0x14)
    return find_entry(image, base, root_sector, root_size, name)


class CliTest(unittest.TestCase):
    def setUp(self):
        os.makedirs(TMP_ROOT, exist_ok=True)
        self.tmp = tempfile.mkdtemp(prefix="xu-cli-", dir=TMP_ROOT)

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def path(self, *parts):
        return os.path.join(self.tmp, *parts)

    def assert_tree(self, root, expected):
        self.assertEqual(tree_files(root), expected)

    def test_iso_standard_bases_extract_exact_bytes(self):
        files = fixture.sample_files()
        for base in fixture.STANDARD_BASES:
            with self.subTest(base=hex(base)):
                iso = self.path("game-%x.iso" % base)
                fixture.build(iso, files, base=base)
                out = self.path("out-%x" % base)
                proc = run("-a", "-o", out, iso)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual(sorted(os.listdir(out)), ["game-%x" % base])
                self.assert_tree(os.path.join(out, "game-%x" % base), files)

    def test_all_padding_empty_directory_extracts(self):
        # Real Xbox discs encode an empty directory as a full sector of 0xFF.
        # The first field is then the 0xFFFF null pointer; treating it as an
        # entry produced a 0xFF-filled name and an out-of-image sector.
        files = {
            "default.xbe": b"XBEH",
            "Assets/sound/dialog/orc_1/line.wav": b"dialog line\n",
        }
        iso = self.path("game.iso")
        fixture.build(iso, files,
                      dirs=["Assets/sound/dialog/dm7"])
        out = self.path("out")
        proc = run("-a", "-o", out, iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        root = os.path.join(out, "game")
        self.assert_tree(root, files)
        empty = os.path.join(root, "Assets/sound/dialog/dm7")
        self.assertTrue(os.path.isdir(empty))
        self.assertEqual(os.listdir(empty), [])

    def test_padding_sentinel_ignores_hostile_payload(self):
        # A padded empty directory must be treated as empty even if the rest
        # of the sector contains bytes that look like an out-of-range entry.
        files = {"default.xbe": b"XBEH"}
        iso = self.path("game.iso")
        fixture.build(iso, files, dirs=["empty"])
        sector, size, _offset = root_entry(iso, 0, "empty")
        self.assertEqual(size, fixture.SECTOR)
        hostile = struct.pack("<HIIBB", 0, 0x00FFFFFF, 0xFFFFFFFF, 0x10, 255)
        hostile += b"\xff" * 255
        fixture.write_patched(iso, 0, sector * fixture.SECTOR + 2, hostile)
        out = self.path("out")
        proc = run("-a", "-o", out, iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        root = os.path.join(out, "game")
        self.assert_tree(root, files)
        self.assertEqual(os.listdir(os.path.join(root, "empty")), [])

    def test_directory_cycle_is_still_rejected(self):
        files = {
            "default.xbe": b"XBEH",
            "loop/child/data.bin": b"cycle\n",
        }
        iso = self.path("game.iso")
        fixture.build(iso, files)
        loop_sector, loop_size, _offset = root_entry(iso, 0, "loop")
        _child_sector, _child_size, child_offset = find_entry(
            iso, 0, loop_sector, loop_size, "child")
        # Point the child directory back at its parent.
        fixture.write_patched(iso, 0,
                              loop_sector * fixture.SECTOR + child_offset + 4,
                              struct.pack("<I", loop_sector))
        out = self.path("out")
        proc = run("-a", "-o", out, iso)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("cycle", proc.stderr)
        self.assertFalse(os.path.exists(os.path.join(out, "game")))

    def test_zip_and_7z_embedded_iso(self):
        files = fixture.sample_files()
        iso = self.path("game.iso")
        fixture.build(iso, files)
        for fmt in ("zip", "7z"):
            with self.subTest(fmt=fmt):
                archive = self.path("game.%s" % fmt)
                mkarchive(fmt, archive, [("discs/game.iso", iso)])
                out = self.path("out-%s" % fmt)
                proc = run("-a", "-o", out, archive)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual(os.listdir(out), ["game"])
                self.assert_tree(os.path.join(out, "game"), files)

    def test_multiple_inner_isos_get_distinct_folder_names(self):
        one = {"default.xbe": b"ONE"}
        two = {"default.xbe": b"TWO"}
        iso_one = self.path("one.iso")
        iso_two = self.path("two.iso")
        fixture.build(iso_one, one)
        fixture.build(iso_two, two)
        archive = self.path("multi.zip")
        mkarchive("zip", archive, [
            ("alpha/alpha game.iso", iso_one),
            ("beta/nested/other.iso", iso_two),
        ])
        out = self.path("out")
        proc = run("-a", "-o", out, archive)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(sorted(os.listdir(out)),
                         ["alpha game", "other"])
        self.assert_tree(os.path.join(out, "alpha game"), one)
        self.assert_tree(os.path.join(out, "other"), two)

    def test_existing_policies_error_skip_suffix(self):
        files = {"default.xbe": b"NEW"}
        iso = self.path("game.iso")
        fixture.build(iso, files)
        out = self.path("out")
        os.makedirs(os.path.join(out, "game"))
        with open(os.path.join(out, "game", "marker"), "wb") as handle:
            handle.write(b"old")

        proc = run("-a", "-o", out, iso)
        self.assertEqual(proc.returncode, 1)
        self.assertIn("already exists", proc.stderr)
        self.assertEqual(os.listdir(os.path.join(out, "game")), ["marker"])

        proc = run("-a", "-o", out, "--existing", "skip", iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("skipped 1", proc.stdout)
        self.assertEqual(os.listdir(os.path.join(out, "game")), ["marker"])

        proc = run("-a", "-o", out, "--existing", "suffix", iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertTrue(os.path.isfile(os.path.join(out, "game (2)",
                                                   "default.xbe")))
        self.assertEqual(os.listdir(os.path.join(out, "game")), ["marker"])

    def test_recursive_list_and_dry_run(self):
        files = {"default.xbe": b"X"}
        nested = self.path("root", "sub")
        os.makedirs(nested)
        iso = os.path.join(nested, "game.iso")
        fixture.build(iso, files)

        proc = run("--list", self.path("root"))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("game.iso", proc.stdout)
        self.assertIn("[ISO]", proc.stdout)

        proc = run("--list", "--no-recursive", self.path("root"))
        self.assertEqual(proc.returncode, 3)

        out = self.path("dry-out")
        proc = run("--dry-run", "-o", out, iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(os.path.join(out, "game"), proc.stdout)
        self.assertFalse(os.path.exists(out),
                         "dry run must not create or write output")

    def test_malformed_closing_magic_and_out_of_bounds(self):
        iso = self.path("bad.iso")
        fixture.build(iso, {"default.xbe": b"X"}, closing=False)
        out = self.path("out-bad")
        proc = run("-a", "-o", out, iso)
        self.assertNotEqual(proc.returncode, 0)
        self.assertFalse(os.path.exists(os.path.join(out, "bad")))

        iso2 = self.path("oob.iso")
        fixture.build(iso2, {"default.xbe": b"X"})
        # Point the root directory table far beyond the end of the image.
        fixture.write_patched(iso2, 0, 0x10000 + 0x14,
                              struct.pack("<I", 0x00FFFFFF))
        out2 = self.path("out-oob")
        proc = run("-a", "-o", out2, iso2)
        self.assertNotEqual(proc.returncode, 0)
        self.assertFalse(os.path.exists(os.path.join(out2, "oob")))

    def test_zip_traversal_is_rejected(self):
        iso = self.path("evil.iso")
        fixture.build(iso, {"default.xbe": b"EVIL"})
        archive = self.path("evil.zip")
        mkarchive("zip", archive, [("../evil.iso", iso)])
        out = self.path("out")
        os.makedirs(out)
        proc = run("-a", "-o", out, archive)
        self.assertNotEqual(proc.returncode, 0)
        self.assertFalse(os.path.exists(self.path("evil")))
        self.assertFalse(os.path.exists(os.path.join(out, "evil")))
        self.assertEqual(os.listdir(out), [])

    def test_preexisting_symlink_output_is_rejected(self):
        # Keep this on a local filesystem; TMP_ROOT may be CIFS, which cannot
        # create the symlink this test needs.
        os.makedirs(LOCAL_TMP_ROOT, exist_ok=True)
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.tmp = tempfile.mkdtemp(prefix="xu-cli-symlink-",
                                    dir=LOCAL_TMP_ROOT)
        self.addCleanup(shutil.rmtree, self.tmp, True)
        iso = self.path("game.iso")
        fixture.build(iso, {"default.xbe": b"NEW"})
        out = self.path("out")
        target = self.path("target")
        os.makedirs(out)
        os.makedirs(target)
        os.symlink(target, os.path.join(out, "game"))

        proc = run("-a", "-o", out, iso)
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(os.listdir(target), [])
        self.assertTrue(os.path.islink(os.path.join(out, "game")))

        proc = run("-a", "-o", out, "--existing", "suffix", iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(os.listdir(target), [],
                         "suffix policy must not follow the symlink")
        self.assertTrue(os.path.isdir(os.path.join(out, "game (2)")))

    def test_max_total_bytes_zero_disables_limit_for_archives(self):
        files = {"default.xbe": b"X" * 4096}
        iso = self.path("game.iso")
        fixture.build(iso, files)
        archive = self.path("game.zip")
        mkarchive("zip", archive, [("game.iso", iso)])
        out = self.path("out")
        proc = run("-a", "-o", out, "--max-total-bytes", "0", archive)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assert_tree(os.path.join(out, "game"), files)

    def test_progress_default_and_verbose_phase_statuses(self):
        iso = self.path("game.iso")
        fixture.build(iso, {"default.xbe": b"X"})
        out = self.path("out")
        proc = run("-a", "-o", out, iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("Scanning", proc.stderr)
        self.assertIn("Scan complete:", proc.stderr)
        self.assertIn("Complete:", proc.stderr)
        out2 = self.path("out-verbose")
        proc = run("-a", "-v", "-o", out2, iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("Extracting", proc.stderr)
        self.assertIn("done:", proc.stderr)

    def test_progress_zip_spool_reports_bytes_and_percent(self):
        iso = self.path("disc.iso")
        fixture.build(iso, {"default.xbe": b"X" * 2048})
        archive = self.path("disc.zip")
        mkarchive("zip", archive, [("disc.iso", iso)])
        out = self.path("out")
        proc = run("-a", "-v", "-o", out, archive)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("Inspecting archive", proc.stderr)
        self.assertIn("Spooling", proc.stderr)
        self.assertIn("%", proc.stderr)

    def test_progress_direct_iso_final_line_is_100(self):
        payload = b"D" * (3 * 1024 * 1024 + 123)
        iso = self.path("big.iso")
        fixture.build(iso, {"big.bin": payload})
        out = self.path("out")
        proc = run("-a", "-o", out, iso, env=PROGRESS_ENV)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        lines = [line for line in proc.stderr.splitlines()
                 if "Extracting big/big.bin:" in line]
        self.assertTrue(lines, proc.stderr)
        self.assertIn("(100%)", lines[-1], proc.stderr)
        percentages = [int(match.group(1)) for line in lines
                       for match in [re.search(r"\((\d+)%\)", line)]
                       if match]
        self.assertTrue(any(pct < 100 for pct in percentages), lines)
        self.assertTrue(os.path.isfile(os.path.join(out, "big", "big.bin")))

    def test_progress_loose_archive_final_line_is_100(self):
        payload = b"L" * (3 * 1024 * 1024 + 9)
        source = self.path("big.bin")
        with open(source, "wb") as handle:
            handle.write(payload)
        archive = self.path("loose.zip")
        mkarchive("zip", archive, [("big.bin", source)])
        out = self.path("out")
        proc = run("-a", "-o", out, archive, env=PROGRESS_ENV)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        lines = [line for line in proc.stderr.splitlines()
                 if "Extracting big.bin:" in line]
        self.assertTrue(lines, proc.stderr)
        self.assertIn("(100%)", lines[-1], proc.stderr)
        percentages = [int(match.group(1)) for line in lines
                       for match in [re.search(r"\((\d+)%\)", line)]
                       if match]
        self.assertTrue(any(pct < 100 for pct in percentages), lines)

    def test_progress_quiet_never_emits_completion(self):
        payload = b"Q" * (3 * 1024 * 1024)
        iso = self.path("quiet.iso")
        fixture.build(iso, {"big.bin": payload})
        out = self.path("out")
        proc = run("-a", "-q", "-o", out, iso, env=PROGRESS_ENV)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stderr, "")
        self.assertTrue(os.path.isfile(os.path.join(out, "quiet", "big.bin")))

    def test_progress_failure_never_reports_100(self):
        payload = b"F" * (3 * 1024 * 1024)
        source = self.path("big.bin")
        with open(source, "wb") as handle:
            handle.write(payload)
        archive = self.path("fail.zip")
        mkarchive("zip", archive, [("big.bin", source)])
        out = self.path("out")
        proc = run("-a", "-o", out, "--max-total-bytes", "1M", archive,
                   env=PROGRESS_ENV)
        self.assertEqual(proc.returncode, 1, proc.stderr)
        lines = [line for line in proc.stderr.splitlines()
                 if "Extracting big.bin:" in line]
        self.assertTrue(lines, proc.stderr)
        self.assertNotIn("(100%)", proc.stderr)
        self.assertFalse(os.path.exists(os.path.join(out, "fail")))

    def test_progress_zero_size_direct_completion_is_meaningful(self):
        iso = self.path("zero.iso")
        fixture.build(iso, {"empty.dat": b""})
        out = self.path("out")
        proc = run("-a", "-v", "-o", out, iso, env=PROGRESS_ENV)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        lines = [line for line in proc.stderr.splitlines()
                 if "Extracting zero/empty.dat:" in line]
        self.assertTrue(lines, proc.stderr)
        self.assertIn("0 B (100%)", lines[-1])
        self.assertNotIn("nan", lines[-1].lower())
        self.assertNotIn("inf", lines[-1].lower())
        self.assertEqual(
            os.path.getsize(os.path.join(out, "zero", "empty.dat")), 0)

    def test_progress_zero_size_loose_completion_is_meaningful(self):
        source = self.path("empty.dat")
        with open(source, "wb"):
            pass
        archive = self.path("zero.zip")
        mkarchive("zip", archive, [("empty.dat", source)])
        out = self.path("out")
        proc = run("-a", "-v", "-o", out, archive, env=PROGRESS_ENV)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        lines = [line for line in proc.stderr.splitlines()
                 if "Extracting empty.dat:" in line]
        self.assertTrue(lines, proc.stderr)
        self.assertIn("0 B (100%)", lines[-1])
        self.assertEqual(
            os.path.getsize(os.path.join(out, "zero", "empty.dat")), 0)

    def test_progress_spool_100_line_is_not_duplicated(self):
        fake = self.path("fake.iso")
        with open(fake, "wb") as handle:
            handle.write(b"\x00" * 1024)
        archive = self.path("fake.zip")
        mkarchive("zip", archive, [("fake.iso", fake)])
        out = self.path("out")
        proc = run("-a", "-o", out, archive, env=PROGRESS_ENV)
        # The member is not a valid XDVDFS image, so extraction fails, but the
        # spool phase itself still completes and must report 100% exactly once.
        self.assertNotEqual(proc.returncode, 0)
        lines = [line for line in proc.stderr.splitlines()
                 if line.startswith("Spooling fake.iso:")]
        self.assertTrue(lines, proc.stderr)
        completions = [line for line in lines if "(100%)" in line]
        self.assertEqual(len(completions), 1, lines)

    def test_progress_quiet_and_list_stdout_is_clean(self):
        iso = self.path("game.iso")
        fixture.build(iso, {"default.xbe": b"X"})
        out = self.path("out")
        proc = run("-a", "-q", "-o", out, iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("Scanning", proc.stderr)
        self.assertNotIn("Complete:", proc.stderr)
        self.assertNotIn("Extracting", proc.stderr)

        proc = run("--list", iso)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertTrue(proc.stdout.startswith("[ISO] "), proc.stdout)
        self.assertIn(iso, proc.stdout)
        self.assertNotIn("Scanning", proc.stdout)
        self.assertNotIn("Complete:", proc.stdout)

    def test_skip_plus_failure_returns_nonzero(self):
        good = self.path("good.iso")
        bad = self.path("bad.iso")
        fixture.build(good, {"default.xbe": b"GOOD"})
        fixture.build(bad, {"default.xbe": b"BAD"}, closing=False)
        out = self.path("out")
        os.makedirs(os.path.join(out, "good"))
        proc = run("-a", "-o", out, "--existing", "skip", good, bad)
        self.assertEqual(proc.returncode, 1)
        self.assertIn("skipped 1", proc.stdout)
        self.assertIn("failed 1", proc.stdout)
        self.assertEqual(os.listdir(os.path.join(out, "good")), [])


def main():
    global BINARY, MKARCHIVE
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True)
    parser.add_argument("--mkarchive", required=True)
    args, rest = parser.parse_known_args()
    BINARY = os.path.abspath(args.binary)
    MKARCHIVE = os.path.abspath(args.mkarchive)
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2)


if __name__ == "__main__":
    main()