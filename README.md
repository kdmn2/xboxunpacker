# xboxunpacker

`xboxunpacker` scans for original Xbox / Xbox 360 XDVDFS disc images and for
ZIP, 7z or RAR archives that contain them, then extracts each game into a new
directory.

The output directory name comes from the **ISO file name only**. The tool does
not parse XBE metadata or game-title databases, so it never renames a game
using an internal title. For example, `Halo 2.iso` becomes `Halo 2/`.

> Status: the automated test suite uses small synthetic XDVDFS images. The
> empty-directory fix in v1.0.2 was also checked by hand against original Xbox
> discs (Dead or Alive 2 and 007: Agent Under Fire) and an Xbox 360 disc
> (Need for Speed); for 007: Agent Under Fire every extracted file was compared
> by SHA-256 against an independent extract-xiso tree. These spot checks are
> not a compatibility guarantee: other discs, regions, partition layouts,
> archive variants and compression methods remain unverified. Try a disposable
> copy of a real image before relying on the tool for a library.

## Usage

```text
xboxunpacker [OPTIONS] [PATH...]
```

With **no paths**, the current directory is scanned recursively and, when a
terminal is available, an interactive checkbox picker is shown:

- `Space` toggle the current entry and move down
- `a` / `n` select all / none
- `j`/`k` or arrow keys move
- `Enter` extract the selected games
- `q`, `Esc` or `Ctrl-C` cancel

If there is no usable terminal, a numbered fallback prompt accepts selections
such as `1,3-5`, `all` or `none`; an empty line cancels.

When one or more `PATH` arguments are given, every matching candidate is
selected non-interactively. Use `--list` or `--dry-run` first if you want to
review what would happen.

### Options

| Option | Meaning |
| --- | --- |
| `-o, --output DIR` | Parent directory for extracted game folders (default: `.`). |
| `-a, --all, -y, --yes` | Select all candidates without showing the picker. |
| `-l, --list` | List candidates and exit. Unusable candidates are marked. |
| `-n, --dry-run` | Print planned output names and exit without writing. |
| `--existing POLICY` | `error` (default), `skip`, or `suffix`. Controls what happens when the output folder already exists. |
| `-r, --recursive` | Recurse into subdirectories (default). |
| `--no-recursive` | Scan only the specified directory level. |
| `--temp-dir DIR` | Where ISOs found inside archives are spooled (default: the output directory). |
| `--max-total-bytes N` | Per-game extracted-data limit. Accepts `K`/`M`/`G`/`T` suffixes. Default `64G`; `0` disables the limit. |
| `--no-color` | Accepted for compatibility; output is plain text. |
| `-v, --verbose` | Show per-file progress. |
| `-q, --quiet` | Suppress warnings and the final summary. |
| `-h, --help` | Show help. |
| `-V, --version` | Show version. |

`PATH` may name an ISO image, an archive, or a directory. A directory is walked
recursively unless `--no-recursive` is used.

Progress and status messages are written to stderr, so stdout stays clean for
`--list` and `--dry-run` output. Scanning, inspection, spooling and extraction
phases report their current state; byte counters and percentages are throttled
to about one update per second (and update a single line on a terminal). When
an operation has emitted progress, its final update is forced so a successful
operation ends with a single 100% line; a failed operation never prints a
completion line. Members whose uncompressed size is not known in advance
finish with their completed byte count and `(done)` instead of a percentage.
`--verbose` adds per-file detail, while `--quiet` suppresses all status output.

### Examples

```sh
# Pick games interactively from the current directory tree.
xboxunpacker

# Extract everything found below ./library into ./output.
xboxunpacker --all --output output library

# See what a directory contains without extracting.
xboxunpacker --list library

# Show the planned folder names.
xboxunpacker --dry-run --output output library

# Keep existing output folders by adding " (2)", " (3)", ...
xboxunpacker --all --existing suffix -o output library
```

### Exit status

| Code | Meaning |
| --- | --- |
| `0` | All selected games extracted successfully. |
| `1` | At least one game failed, or `--dry-run` found an unusable candidate. |
| `2` | Usage error, scan error, or UI error. |
| `3` | No Xbox images or supported archives were found. |
| `130` | Cancelled or interrupted (for example `q` or `SIGINT`). |

## Supported input

### Disc images

- Raw XDVDFS images (`.iso`, `.xiso`) with the
  `MICROSOFT*XBOX*MEDIA` volume signature.
- Base offsets `0`, `0x0FD90000`, `0x02080000` and `0x18300000` are probed
  first, which covers the common original Xbox and XGD partition layouts.
- If none of those match, the first ~1 GiB is scanned for a valid XDVDFS
  volume descriptor.
- Both the opening and closing volume signatures must be present.

ISO 9660/UDF-only images are not Xbox images and are rejected with a message.
Partition tables, GOD containers, CCI/CSO/ZSO compressed images and other
container formats are not parsed.

The extractor walks the XDVDFS directory B-tree and writes regular files and
directories. It does not use XBE metadata, timestamps or disc title data.

### Archives

The scanner recognizes inputs by file name only: `.iso`/`.xiso` disc images
and `.zip`, `.7z` or `.rar` archives, plus the multipart RAR/ZIP/7z naming
patterns listed below. Files with other extensions are not offered, even when
their contents begin with ZIP, 7z, RAR or XDVDFS signature bytes. Explicitly
naming an unsupported regular file is reported as an error.

- If an archive contains one or more `.iso`/`.xiso` members, each ISO is
  extracted as its own game. Other loose files in that archive are ignored.
- If an archive contains no ISO member, its regular files and directories are
  extracted into one folder named after the archive. This supports archives of
  already-unpacked game files.
- Symlink and hardlink entries are skipped; special files are skipped.
- RAR multi-volume sets (`name.partNN.rar`, and old-style `name.rar` +
  `.r00`/`.s00` parts) are grouped and read when every part through the first
  volume is present.
- Split ZIP (`.z01`/`.zip`) and split 7z (`.7z.001`) sets are detected but
  deliberately rejected. They are not merged.
- Encrypted archives are not supported. The bundled libarchive is built
  without OpenSSL, and encrypted entries or encrypted RAR headers produce an
  error instead of partial output.
- RAR support is read-only and limited to what the bundled libarchive release
  can decode. Unsupported compression methods or other RAR variants fail with
  a libarchive error.
- ZIP/7z/RAR members larger than the configured limit, truncated members and
  archives with too many entries are rejected.

## Output naming and safety

Names are derived as follows:

- ISO file: basename with `.iso` or `.xiso` removed.
- ISO inside an archive: member basename with `.iso` or `.xiso` removed.
- Loose archive: archive basename with `.zip`/`.7z`/`.rar` and common
  multi-part suffixes (`.partNN.rar`, `.rNN`, `.sNN`, `.zNN`, `.7z.NNN`,
  `.zip.NNN`) removed.

The result is sanitized into a single portable path component: control
characters and the characters `/\<>:"|?*` become `_`, leading/trailing spaces
and dots are trimmed, Windows-reserved device names are prefixed with `_`, and
an empty result becomes `Xbox Game`. Names are limited to 200 bytes.

Security properties:

- Archive-controlled paths are rejected if they are absolute, contain `..`, use
  Windows drive syntax, or contain unsafe/control characters.
- Archive-controlled directory traversal uses directory file descriptors with
  `O_NOFOLLOW`; files are created with `O_EXCL` and an existing file is never
  overwritten. Symlinks and special files in archives are not written.
- Each game is extracted into a newly created directory. A failed or
  interrupted extraction removes that partial directory.
- Entry counts, directory-table sizes, recursion depth and extracted bytes are
  bounded.
- Embedded ISOs are spooled to a temporary file, with a free-space check when
  the archive declares the member size.

These checks assume the **output directory and `--temp-dir` are trusted paths**
chosen by the user. Do not point them at a directory writable by an untrusted
third party. The tool does not sandbox libarchive: decompression and metadata
parsing are still performed in-process. For unknown or hostile inputs, use a
trustworthy binary, a current libarchive release, a tight
`--max-total-bytes`, and an OS-level sandbox or unprivileged account.

## Build

Requirements:

- Linux with a C17 compiler and CMake >= 3.20
- `file` and `ldd` (used by the binary verification test)
- Python 3 (tests only)
- static development libraries for zlib, bzip2, liblzma (xz), LZ4 and Zstandard

The build deliberately prefers `.a` libraries. On Debian/Ubuntu the packages
are `zlib1g-dev`, `libbz2-dev`, `liblzma-dev`, `liblz4-dev` and `libzstd-dev`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

The build produces `build/xboxunpacker`; the ready-to-use release binary is
the stripped copy at `dist/xboxunpacker`. To refresh it:

```sh
mkdir -p dist
cp build/xboxunpacker dist/xboxunpacker
strip --strip-unneeded dist/xboxunpacker
```

The test helper `mkarchive` is also built. The default release build is a fully
static ELF (no program interpreter and no `DT_NEEDED` entries).

### Sanitizer build

Use a separate build directory so the release build is untouched:

```sh
cmake -S . -B build-asan \
      -DCMAKE_BUILD_TYPE=Debug \
      -DXBOXUNPACKER_SANITIZE=ON \
      -DXBOXUNPACKER_STATIC=OFF
cmake --build build-asan -j"$(nproc)"
ctest --test-dir build-asan --output-on-failure
```

The sanitizer option takes precedence over `XBOXUNPACKER_STATIC`; passing
`OFF` makes the intent explicit. The `binary_elf` test is invoked with
`--allow-dynamic` in that build.

### Tests

| Test | What it covers |
| --- | --- |
| `cli` | Command-line scanning, listing, dry-run, extraction, progress completion and failure paths using synthetic fixtures. |
| `scan` | Input-extension filtering: unsupported files and misleading ZIP/7z/RAR/XDVDFS magic are not offered by `--list` or the picker, and explicit unsupported files fail clearly. |
| `ui_pty` | Real PTY smoke tests: no-argument recursive picker, `Space`+`Enter` extraction, `q` cancellation, terminal restoration after `SIGINT`. |
| `binary_elf` | ELF interpreter/`DT_NEEDED`, `file` and `ldd` checks that the release binary is static. |

### Real-disc verification

The regression tests remain synthetic so they can run anywhere. In addition,
the v1.0.2 empty-directory fix was checked by hand against these real images:

- Dead or Alive 2 (original Xbox)
- 007: Agent Under Fire (original Xbox, ZIP-wrapped image); all 318 extracted
  files matched an independent extract-xiso tree by SHA-256
- Need for Speed (Xbox 360)

These are spot checks, not an automated compatibility matrix or a promise that
every disc, region or archive variant works.

## Third-party software and static glibc

Bundled libarchive and the system compression libraries statically linked into
the release binary, with versions and licenses, are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Notes about the vendored tree
are in [third_party/README.md](third_party/README.md).

The release binary links **glibc statically**. glibc is distributed under the
GNU Lesser General Public License, version 2.1 or later (with some files under
other compatible licenses). If you distribute a statically linked binary, the
LGPL may require you to provide the corresponding source and the object files
or other materials needed for a recipient to relink the application with a
modified glibc. This repository includes all application and libarchive
sources and builds reproducibly with the commands above; a distributor should
ship those sources, the exact toolchain/library versions used, and any object
files or relinking mechanism required by the LGPL. The binary also contains
the GCC runtime, which is covered by the GCC Runtime Library Exception.

**No full legal review of this project or its binary has been performed.**
The preceding paragraphs are implementation notes, not legal advice; consult
qualified counsel before distributing the static binary.