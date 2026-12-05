# Third-party notices

`xboxunpacker` is built from the source in this repository plus the bundled
libarchive tree and the following system libraries. The release executable is
statically linked against these libraries; their code is therefore present in
the distributed binary.

This list records the versions and licenses observed in the build environment
(Ubuntu 26.04, GCC 15.2, glibc 2.43). It is a summary, not a replacement for
the license texts. Where a component ships a complete license file in this
repository, that file controls.

## Components

| Component | Version | License | Notes |
| --- | --- | --- | --- |
| libarchive | 3.8.11 | BSD 2-Clause | Bundled in `third_party/libarchive`. Its `COPYING` file also notes UC Regents portions, public-domain files, and BLAKE2 files offered under CC0 1.0, OpenSSL or Apache 2.0. |
| zlib | 1.3.1 | Zlib | `zlib1g-dev` `1:1.3.dfsg+really1.3.1-1ubuntu3.2`. ZIP deflate and gzip filters. |
| bzip2 | 1.0.8 | bzip2 license (BSD-style, 4 clauses) | `libbz2-dev` `1.0.8-6ubuntu0.1`. |
| XZ Utils / liblzma | 5.8.3 | 0BSD (liblzma) | `liblzma-dev` `5.8.3-1ubuntu0.1`. The linked library is liblzma, which upstream places under 0BSD. Other files in the source package use GPL/LGPL but are not part of the linked library. |
| LZ4 | 1.10.0 | BSD 2-Clause (library) | `liblz4-dev` `1.10.0-8`. The linked `lib/*` code is BSD-2-Clause. |
| Zstandard | 1.5.7 | BSD 3-Clause (or GPL-2) | `libzstd-dev` `1.5.7+dfsg-3`. Used under the BSD-3-Clause option. |
| GNU C Library (glibc) | 2.43 | LGPL-2.1-or-later; some files under other compatible licenses | Statically linked with `-static`. See the relinking note below. |
| GCC runtime library (libgcc) | GCC 15.2.0 | GPL-3.0-or-later WITH GCC Runtime Library Exception | Statically linked by GCC. |

The build linked these exact static archives:

```text
/usr/lib/x86_64-linux-gnu/libz.a
/usr/lib/x86_64-linux-gnu/libbz2.a
/usr/lib/x86_64-linux-gnu/liblzma.a
/usr/lib/x86_64-linux-gnu/liblz4.a
/usr/lib/x86_64-linux-gnu/libzstd.a
```

## libarchive build configuration

libarchive is built as a static library (`BUILD_SHARED_LIBS=OFF`,
`archive_static`) from `third_party/libarchive`. The effective configuration
used for this release binary is:

```text
ENABLE_ZLIB=ON        ENABLE_BZip2=ON      ENABLE_LZMA=ON
ENABLE_LZ4=ON         ENABLE_ZSTD=ON       ENABLE_OPENSSL=OFF
ENABLE_MBEDTLS=OFF    ENABLE_NETTLE=OFF    ENABLE_MD=OFF
ENABLE_LIBB2=OFF      ENABLE_LZO=OFF       ENABLE_LIBXML2=OFF
ENABLE_BSDXML=OFF     ENABLE_EXPAT=OFF     ENABLE_ICONV=OFF
ENABLE_XATTR=OFF      ENABLE_ACL=OFF       ENABLE_PCREPOSIX=OFF
ENABLE_PCRE2POSIX=OFF ENABLE_TAR=OFF       ENABLE_CPIO=OFF
ENABLE_CAT=OFF        ENABLE_UNZIP=OFF     ENABLE_TEST=OFF
ENABLE_INSTALL=OFF    BUILD_SHARED_LIBS=OFF
```

Consequences relevant to users:

- Deflate, bzip2, LZMA/xz, LZ4 and Zstandard decompression are available where
  the container format uses them.
- There is no OpenSSL/MbedTLS/Nettle provider and no libb2; encrypted archive
  content is not supported.
- There is no iconv; ZIP names fall back to libarchive's CP437 handling.
- xattr, ACL and XML features are disabled.

## Source and license texts

- Bundled libarchive: `third_party/libarchive/COPYING` and
  `third_party/libarchive/README.md`.
- System libraries: the license texts are installed by the distribution
  packages, for example `/usr/share/doc/zlib1g-dev/copyright`,
  `/usr/share/doc/libbz2-dev/copyright`,
  `/usr/share/doc/liblzma-dev/copyright`,
  `/usr/share/doc/liblz4-dev/copyright`,
  `/usr/share/doc/libzstd-dev/copyright`, and
  `/usr/share/doc/libc6/copyright`.

## Static glibc relinking note

The release binary is statically linked against glibc. glibc is licensed under
the GNU Lesser General Public License, version 2.1 or later, with some files
under other compatible licenses. Static linking can trigger LGPL obligations
to give recipients a way to relink the application with a modified version of
the library. A distributor should provide:

1. the complete corresponding source for the glibc version used (and the
   other LGPL-covered components, if any);
2. the complete source for `xboxunpacker`, including `third_party/libarchive`;
3. the exact build configuration and toolchain versions; and
4. the object files or another mechanism sufficient to relink the application
   against a modified glibc, as required by the applicable license.

The repository can be rebuilt with the commands in `README.md`; the relevant
configuration is `-DCMAKE_BUILD_TYPE=Release` and the default
`XBOXUNPACKER_STATIC=ON`. No full legal review of the project, the binary, or
the distribution obligations has been performed. This notice is not legal
advice; consult qualified counsel before distributing the static binary.