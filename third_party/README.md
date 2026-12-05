# Vendored third-party sources

## libarchive

This directory contains the libarchive **3.8.11** source tree used by
`xboxunpacker` to read ZIP, 7z and RAR archives and their compression filters.

- Upstream: <https://www.libarchive.org/> / <https://github.com/libarchive/libarchive>
- Version: `ARCHIVE_VERSION_ONLY_STRING "3.8.11"`
  (`third_party/libarchive/libarchive/archive.h`)
- License: BSD 2-Clause; see `third_party/libarchive/COPYING` for the full
  notice and the list of files with other licenses (UC Regents portions,
  public-domain files, and BLAKE2 files under CC0 1.0/OpenSSL/Apache 2.0).

The root `CMakeLists.txt` adds this source tree with
`add_subdirectory(third_party/libarchive EXCLUDE_FROM_ALL)` and links the
static target `archive_static`. The important build options are also set in
the root file: shared libraries and install/test programs are off; OpenSSL,
MbedTLS, Nettle, libb2, LZO, XML, iconv, xattr and ACL support are off; zlib,
bzip2, liblzma, LZ4 and Zstandard are on when their static development
libraries are available.

Keep the version in this directory in sync with the version recorded in
`THIRD_PARTY_NOTICES.md` if you update the vendored tree. Updating libarchive
should be followed by a release build and the full CTest suite.