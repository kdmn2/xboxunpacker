#!/usr/bin/env python3
"""Smoke-test the interactive picker through a real pseudo-terminal.

The tests build a tiny, self-contained XDVDFS image so they do not depend on
the archive fixtures.  They exercise the no-argument recursive scan path,
Space+Enter extraction, q cancellation and SIGINT terminal restoration.
"""

import argparse
import errno
import fcntl
import os
import pty
import select
import shutil
import signal
import struct
import sys
import tempfile
import termios
import time
import unittest

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"
DEFAULT_XBE = b"XBEH" + b"\x00" * 60

BINARY = None
TIMEOUT = 20.0


def write_minimal_iso(path):
    """Write a one-file XDVDFS image that the extractor accepts."""
    name = b"default.xbe"
    entry = struct.pack("<HHIIBB", 0, 0, 34, len(DEFAULT_XBE), 0, len(name))
    entry += name
    entry += b"\x00" * ((4 - len(entry) % 4) % 4)

    volume = bytearray(SECTOR)
    volume[0:len(MAGIC)] = MAGIC
    volume[SECTOR - len(MAGIC):SECTOR] = MAGIC
    # Root directory sector (33) and the byte length of its table.
    struct.pack_into("<II", volume, 0x14, 33, len(entry))

    with open(path, "wb") as image:
        image.truncate(35 * SECTOR)
        image.seek(0x10000)
        image.write(volume)
        image.seek(33 * SECTOR)
        image.write(entry)
        image.seek(34 * SECTOR)
        image.write(DEFAULT_XBE)


class PtyApp:
    """Run a program on the controlling side of a fresh pty."""

    def __init__(self, binary, cwd):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:  # pragma: no cover - runs in the forked child
            try:
                os.chdir(cwd)
                env = os.environ.copy()
                env["TERM"] = "xterm"
                os.execve(binary, [binary], env)
            finally:
                os._exit(127)

        self.buf = bytearray()
        self.status = None
        self.eof = False
        try:
            fcntl.ioctl(self.fd, termios.TIOCSWINSZ,
                        struct.pack("HHHH", 24, 80, 0, 0))
        except OSError:
            pass

    def _reap(self):
        if self.status is None:
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid == self.pid:
                self.status = status
        return self.status

    def _read_some(self, timeout):
        if self.eof:
            return False
        ready, _, _ = select.select([self.fd], [], [], timeout)
        if not ready:
            return False
        try:
            chunk = os.read(self.fd, 65536)
        except OSError as exc:
            if exc.errno == errno.EIO:
                self.eof = True
                return False
            raise
        if not chunk:
            self.eof = True
            return False
        self.buf.extend(chunk)
        return True

    def _drain(self, quiet=0.1):
        while self._read_some(quiet):
            pass

    def expect(self, needle, timeout=None):
        deadline = time.monotonic() + (TIMEOUT if timeout is None else timeout)
        while needle not in self.buf:
            if self._reap() is not None:
                self._drain(0)
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            self._read_some(min(0.1, remaining))
        if needle not in self.buf:
            raise AssertionError(
                "timed out waiting for %r; output so far:\n%s" %
                (needle, bytes(self.buf).decode("utf-8", "replace")))

    def send(self, data):
        os.write(self.fd, data)

    def wait(self, timeout=None):
        deadline = time.monotonic() + (TIMEOUT if timeout is None else timeout)
        while self._reap() is None:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                os.kill(self.pid, signal.SIGKILL)
                raise AssertionError("program did not exit in time:\n%s" %
                                     bytes(self.buf).decode("utf-8",
                                                            "replace"))
            self._read_some(min(0.1, remaining))
        self._drain(0.1)
        return os.waitstatus_to_exitcode(self.status)

    def lflag(self):
        return termios.tcgetattr(self.fd)[3]

    def close(self):
        if self._reap() is None:
            try:
                os.kill(self.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            try:
                os.waitpid(self.pid, 0)
            except ChildProcessError:
                pass
        try:
            os.close(self.fd)
        except OSError:
            pass
        self.fd = -1

    def output(self):
        return bytes(self.buf)


class UiPtyTests(unittest.TestCase):
    def _starting_image(self, subdirectory=False):
        root = tempfile.mkdtemp(prefix="xboxunpacker-ui-")
        self.addCleanup(shutil.rmtree, root, True)
        image_dir = os.path.join(root, "games") if subdirectory else root
        os.makedirs(image_dir, exist_ok=True)
        write_minimal_iso(os.path.join(image_dir, "My Game.iso"))
        app = PtyApp(BINARY, root)
        self.addCleanup(app.close)
        return root, app

    def _assert_restored(self, app):
        flags = app.lflag()
        self.assertTrue(flags & termios.ECHO,
                        "ECHO was not restored after the picker exited")
        self.assertTrue(flags & termios.ICANON,
                        "ICANON was not restored after the picker exited")
        self.assertIn(b"\x1b[?1049h", app.output(),
                      "picker did not enter the alternate screen")
        self.assertIn(b"\x1b[?1049l", app.output(),
                      "picker did not leave the alternate screen")

    def test_no_args_space_enter_extracts_recursively(self):
        root, app = self._starting_image(subdirectory=True)
        app.expect(b"select games to extract")
        # The header is rendered only after raw mode is active.
        self.assertFalse(app.lflag() & termios.ECHO, "picker is not in raw mode")
        self.assertFalse(app.lflag() & termios.ICANON,
                         "picker is not in raw mode")

        app.send(b" \r")
        code = app.wait()
        output = app.output()

        self.assertEqual(code, 0,
                         "extraction failed:\n%s" %
                         output.decode("utf-8", "replace"))
        self.assertIn(b"Extracted 1 game(s)", output)
        self._assert_restored(app)

        destination = os.path.join(root, "My Game")
        self.assertTrue(os.path.isdir(destination),
                        "expected output directory %r" % destination)
        extracted = os.path.join(destination, "default.xbe")
        self.assertTrue(os.path.isfile(extracted))
        with open(extracted, "rb") as handle:
            self.assertEqual(handle.read(), DEFAULT_XBE)

    def test_q_cancels_without_writing(self):
        root, app = self._starting_image()
        app.expect(b"select games to extract")
        app.send(b"q")
        code = app.wait()
        output = app.output()

        self.assertEqual(code, 130,
                         "unexpected exit code; output:\n%s" %
                         output.decode("utf-8", "replace"))
        self.assertIn(b"Cancelled.", output)
        self._assert_restored(app)
        self.assertFalse(os.path.exists(os.path.join(root, "My Game")))

    def test_sigint_restores_terminal(self):
        root, app = self._starting_image()
        app.expect(b"select games to extract")
        self.assertFalse(app.lflag() & termios.ECHO, "picker is not in raw mode")

        os.kill(app.pid, signal.SIGINT)
        code = app.wait()
        output = app.output()

        self.assertEqual(code, 130,
                         "unexpected exit code; output:\n%s" %
                         output.decode("utf-8", "replace"))
        self.assertIn(b"Cancelled.", output)
        self._assert_restored(app)
        self.assertFalse(os.path.exists(os.path.join(root, "My Game")))


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True,
                        help="path to the xboxunpacker executable")
    parser.add_argument("--timeout", type=float, default=20.0,
                        help="per-step timeout in seconds (default: 20)")
    return parser.parse_args(argv)


def main(argv=None):
    global BINARY, TIMEOUT
    args = parse_args(sys.argv[1:] if argv is None else argv)
    BINARY = os.path.abspath(args.binary)
    TIMEOUT = args.timeout
    if not os.path.isfile(BINARY):
        sys.stderr.write("error: no such executable: %s\n" % BINARY)
        return 2
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(UiPtyTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())