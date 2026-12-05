# Changelog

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
