# Changelog

## v1.0.3 - 2026-12-05

### Changed

- Input eligibility is now based on file name only. The scanner offers
  `.iso`/`.xiso` disc images and `.zip`, `.7z` or `.rar` archives, plus the
  recognized multipart RAR/ZIP/7z naming patterns. Files with other extensions
  are no longer promoted because their contents begin with ZIP, 7z, RAR or
  XDVDFS signature bytes.
- Explicitly naming an unsupported regular file is now a clear error instead
  of silently producing no candidates. Split ZIP (`.z01`/`.zip`) and split 7z
  (`.7z.001`) sets remain detected but explicitly unusable; they are not
  merged.

### Fixed

- Successful extraction and spooling now force exactly one final `100%`
  progress line, emitted after the data has been read and validated. Failed or
  interrupted operations no longer print a completion line.
- Operations with an unknown uncompressed size finish with the completed byte
  count and `(done)` rather than an invalid percentage, and zero-byte files
  report a meaningful `0 B (100%)` completion in verbose output.

### Tests

- Added a `scan` test covering name-only extension filtering, case
  insensitivity, misleading archive/XDVDFS magic, multipart grouping,
  explicitly unusable split sets, explicit unsupported-file errors and picker
  filtering.
- Added CLI progress regression tests for final `100%` on success, no
  completion on failure, quiet mode, zero-byte files and non-duplicated spool
  completion lines.
- The symlink-output test now uses a local temporary directory because CIFS
  mounts cannot create symlinks.

### Build

- Added the `scan` test to CMake. The full suite now runs `cli`, `scan`,
  `ui_pty` and `binary_elf`.

## v1.0.2 - 2026-12-05

### Fixed

- XDVDFS empty directories are now handled correctly. Real Xbox discs encode an
  empty directory as a full sector of `0xFF` padding, so the first field of the
  sector is the `0xFFFF` null pointer. That padding was previously parsed as a
  directory entry, producing a bogus `0xFF`-filled name and an out-of-image
  sector. Such directories are now treated as empty, matching extract-xiso.

### Tests

- The synthetic XDVDFS fixture now encodes empty directories as `0xFF`-padded
  sectors instead of zero-length tables.
- Added regression tests for all-padding empty directories, for padding whose
  remaining bytes look like a hostile out-of-range entry, and for ensuring
  genuine directory cycles are still rejected.

### Verification

- Checked by hand against original Xbox discs (Dead or Alive 2 and
  007: Agent Under Fire) and an Xbox 360 disc (Need for Speed).
- For 007: Agent Under Fire (ZIP-wrapped image), all 318 extracted files
  matched an independent extract-xiso tree by SHA-256.

## v1.0.1 - 2026-12-05

### Added

- Progress and status reporting for scanning, archive inspection, embedded ISO
  spooling and extraction.
- `--verbose` per-file detail and `--quiet` suppression of status output.

### Changed

- Progress is written to stderr so `--list` and `--dry-run` stdout stays clean.
- Byte counters are throttled to about one update per second and update a
  single line on a terminal; control characters in names are sanitized.

## v1.0.0 - 2026-12-05

### Added

- Initial release: recursive scanning for XDVDFS disc images and ZIP, 7z and
  RAR archives, interactive picker, non-interactive extraction, output-name
  sanitization, and a fully static Linux x86_64 release binary.
