#include "xu_archive.h"

#include <archive.h>
#include <archive_entry.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "extract.h"
#include "name.h"
#include "safefs.h"

#define ARCHIVE_BLOCK 10240
#define ARCHIVE_MAX_ENTRIES 2000000ull
#define ARCHIVE_SPACE_MARGIN (16ull * 1024ull * 1024ull)

static void set_archive_error(XErr *err, struct archive *a,
                              const char *what)
{
    const char *msg = archive_error_string(a);

    if (msg != NULL &&
        (strcasestr(msg, "encrypt") != NULL ||
         strcasestr(msg, "passphrase") != NULL ||
         strcasestr(msg, "password") != NULL)) {
        xerr_set(err, "%s: encrypted archive content is not supported (%s)",
                 what, msg);
    } else {
        xerr_set(err, "%s: %s", what,
                 msg != NULL ? msg : "unknown archive error");
    }
}

static struct archive *open_archive(const Candidate *candidate, XErr *err)
{
    struct archive *a;
    int rc;

    a = archive_read_new();
    if (a == NULL) {
        xerr_set(err, "cannot allocate archive reader");
        return NULL;
    }
    /*
     * Register only the built-in decompression filters.  The catch-all
     * helpers (filter_all/format_all) also enable libarchive's external
     * program filters, which would spawn helper binaries such as gzip or
     * lzop; this application must remain a single self-contained binary.
     */
    (void)archive_read_support_filter_none(a);
    (void)archive_read_support_filter_compress(a);
    (void)archive_read_support_filter_gzip(a);
    (void)archive_read_support_filter_bzip2(a);
    (void)archive_read_support_filter_lzma(a);
    (void)archive_read_support_filter_xz(a);
    (void)archive_read_support_filter_zstd(a);
    (void)archive_read_support_filter_lz4(a);
    (void)archive_read_support_filter_uu(a);
    (void)archive_read_support_filter_rpm(a);
    /* Only the three archive formats this tool advertises. */
    (void)archive_read_support_format_zip(a);
    (void)archive_read_support_format_7zip(a);
    (void)archive_read_support_format_rar(a);
    (void)archive_read_support_format_rar5(a);
    /* Needed for legacy ZIP names; harmless if iconv is disabled. */
    (void)archive_read_set_options(a, "hdrcharset=CP437");

    if (candidate->nparts > 1) {
        const char **names = xcalloc(candidate->nparts + 1, sizeof(names[0]));
        size_t i;
        for (i = 0; i < candidate->nparts; i++)
            names[i] = candidate->parts[i];
        names[candidate->nparts] = NULL;
        rc = archive_read_open_filenames(a, names, ARCHIVE_BLOCK);
        free(names);
    } else {
        rc = archive_read_open_filename(a, candidate->parts[0], ARCHIVE_BLOCK);
    }
    if (rc != ARCHIVE_OK) {
        set_archive_error(err, a, "cannot open archive");
        archive_read_free(a);
        return NULL;
    }
    return a;
}

bool archive_path_is_iso(const char *path)
{
    return str_iendswith(path, ".iso") || str_iendswith(path, ".xiso");
}

static const char *entry_path(struct archive_entry *entry)
{
    const char *path = archive_entry_pathname_utf8(entry);

    if (path == NULL)
        path = archive_entry_pathname(entry);
    return path;
}

static bool normalize_path(const char *in, char *out, size_t cap, XErr *err)
{
    size_t i = 0;
    size_t oi = 0;

    if (in == NULL || in[0] == '\0') {
        out[0] = '\0';
        return true;
    }
    if (in[0] == '/' || in[0] == '\\') {
        xerr_set(err, "archive contains an absolute path: %s", in);
        return false;
    }
    while (in[i] != '\0') {
        size_t start;
        size_t clen;

        if (in[i] == '/' || in[i] == '\\') {
            if (oi > 0 && out[oi - 1] != '/') {
                if (oi + 1 >= cap) {
                    xerr_set(err, "archive path is too long");
                    return false;
                }
                out[oi++] = '/';
            }
            i++;
            continue;
        }
        start = i;
        while (in[i] != '\0' && in[i] != '/' && in[i] != '\\')
            i++;
        clen = i - start;
        if (clen == 1 && in[start] == '.')
            continue;
        if (clen == 2 && in[start] == '.' && in[start + 1] == '.') {
            xerr_set(err, "archive contains a '..' path component");
            return false;
        }
        if (clen == 2 && isalpha((unsigned char)in[start]) &&
            in[start + 1] == ':') {
            xerr_set(err, "archive contains a Windows drive path: %s", in);
            return false;
        }
        if (!name_component_valid(in + start, clen, err))
            return false;
        if (oi > 0 && out[oi - 1] != '/') {
            if (oi + 1 >= cap) {
                xerr_set(err, "archive path is too long");
                return false;
            }
            out[oi++] = '/';
        }
        if (oi + clen >= cap) {
            xerr_set(err, "archive path is too long");
            return false;
        }
        memcpy(out + oi, in + start, clen);
        oi += clen;
    }
    if (oi > 0 && out[oi - 1] == '/')
        oi--;
    out[oi] = '\0';
    return true;
}

static void info_add_iso(ArchiveInfo *info, const char *path)
{
    info->iso_members = xrealloc(info->iso_members,
                                 (info->n_iso + 1) *
                                     sizeof(info->iso_members[0]));
    info->iso_members[info->n_iso++] = xstrdup(path);
}

void archive_info_free(ArchiveInfo *info)
{
    size_t i;

    if (info == NULL)
        return;
    for (i = 0; i < info->n_iso; i++)
        free(info->iso_members[i]);
    free(info->iso_members);
    memset(info, 0, sizeof(*info));
}

int archive_inspect(const Candidate *candidate, ArchiveInfo *info,
                    Progress *progress, XErr *err)
{
    struct archive *a;
    struct archive_entry *entry;
    uint64_t entry_count = 0;
    bool root_level = false;
    bool root_valid = true;
    bool have_root = false;
    char root[XU_MAX_COMPONENT + 1];

    memset(info, 0, sizeof(*info));
    a = open_archive(candidate, err);
    if (a == NULL)
        return -1;

    for (;;) {
        int rc = archive_read_next_header(a, &entry);

        if (rc == ARCHIVE_EOF)
            break;
        if (rc != ARCHIVE_OK) {
            set_archive_error(err, a, "cannot read archive entry");
            archive_read_free(a);
            archive_info_free(info);
            return -1;
        }
        if (archive_entry_is_encrypted(entry)) {
            xerr_set(err, "archive is encrypted; encrypted archives are not "
                          "supported");
            archive_read_free(a);
            archive_info_free(info);
            return -1;
        }
        entry_count++;
        if (entry_count > ARCHIVE_MAX_ENTRIES) {
            xerr_set(err, "archive contains too many entries");
            archive_read_free(a);
            archive_info_free(info);
            return -1;
        }
        progress_tick(progress, "Inspecting %s: %llu entries read",
                      candidate->path, (unsigned long long)entry_count);
        {
            const char *raw = entry_path(entry);
            char path[XU_MAX_PATH];
            mode_t type = archive_entry_filetype(entry);
            const char *slash;
            size_t first_len;

            if (raw == NULL) {
                xerr_set(err, "archive contains an undecodable file name");
                archive_read_free(a);
                archive_info_free(info);
                return -1;
            }
            if (!normalize_path(raw, path, sizeof(path), err)) {
                archive_read_free(a);
                archive_info_free(info);
                return -1;
            }
            if (path[0] == '\0')
                continue;
            if (type == AE_IFREG && archive_path_is_iso(path))
                info_add_iso(info, path);
            if (type == AE_IFREG || type == AE_IFDIR) {
                info->has_loose = true;
                slash = strchr(path, '/');
                if (slash == NULL) {
                    root_level = true;
                } else {
                    first_len = (size_t)(slash - path);
                    if (first_len > XU_MAX_COMPONENT)
                        root_valid = false;
                    else if (!have_root) {
                        memcpy(root, path, first_len);
                        root[first_len] = '\0';
                        have_root = true;
                    } else if (strlen(root) != first_len ||
                               memcmp(root, path, first_len) != 0) {
                        root_valid = false;
                    }
                }
            }
            if (type == AE_IFREG) {
                la_int64_t size = archive_entry_size(entry);
                if (size > 0) {
                    if (UINT64_MAX - info->total_size < (uint64_t)size)
                        info->total_size = UINT64_MAX;
                    else
                        info->total_size += (uint64_t)size;
                }
            }
        }
    }

    if (root_valid && have_root && !root_level) {
        info->strip_common = true;
        (void)snprintf(info->common_root, sizeof(info->common_root), "%s",
                       root);
    }
    archive_read_free(a);
    return 0;
}

static int check_free_space(const char *dir, uint64_t need, XErr *err)
{
    struct statvfs vfs;
    uint64_t avail;

    if (need == 0)
        return 0;
    if (statvfs(dir, &vfs) != 0)
        return 0;
    avail = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
    if (need > avail) {
        xerr_set(err,
                 "not enough free space in '%s' for the embedded ISO "
                 "(%llu bytes needed, %llu available)",
                 dir, (unsigned long long)need,
                 (unsigned long long)avail);
        return -1;
    }
    return 0;
}

static int make_temp_fd(const char *dir, int *fd_out, XErr *err)
{
    char path[XU_MAX_PATH];
    int fd;

    if (dir == NULL || *dir == '\0')
        dir = ".";
#ifdef O_TMPFILE
    fd = open(dir, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
    if (fd >= 0) {
        *fd_out = fd;
        return 0;
    }
#endif
    if (snprintf(path, sizeof(path), "%s/xboxunpacker-XXXXXX", dir) >=
        (int)sizeof(path)) {
        xerr_set(err, "temporary directory path is too long");
        return -1;
    }
    fd = mkstemp(path);
    if (fd < 0) {
        xerr_set(err, "cannot create temporary file in '%s': %s", dir,
                 strerror(errno));
        return -1;
    }
    (void)unlink(path);
    (void)fchmod(fd, 0600);
    *fd_out = fd;
    return 0;
}

static int spool_entry(struct archive *a, struct archive_entry *entry,
                       const ExtractCtx *ctx, const char *member_path,
                       int *fd_out, uint64_t *size_out, XErr *err)
{
    const char *dir = ctx->temp_dir != NULL ? ctx->temp_dir : ctx->parent_path;
    int fd;
    uint64_t max_end = 0;
    uint64_t limit = ctx->max_total_bytes;
    bool limit_set = limit != 0;
    la_int64_t declared = archive_entry_size(entry);
    bool size_set = archive_entry_size_is_set(entry);
    bool size_known = size_set && declared >= 0;
    uint64_t total = size_known ? (uint64_t)declared : 0;
    bool first_tick = true;

    if (size_known && total > 0 &&
        check_free_space(dir, total, err) != 0)
        return -1;
    if (make_temp_fd(dir, &fd, err) != 0)
        return -1;
    progress_op_begin(ctx->progress);

    for (;;) {
        const void *buf = NULL;
        size_t len = 0;
        la_int64_t offset = 0;
        int rc = archive_read_data_block(a, &buf, &len, &offset);

        if (rc == ARCHIVE_EOF)
            break;
        if (rc != ARCHIVE_OK) {
            set_archive_error(err, a, "cannot read ISO member data");
            goto fail;
        }
        if (offset < 0) {
            xerr_set(err, "archive member has a negative data offset");
            goto fail;
        }
        if (len == 0)
            continue;
        if (limit_set &&
            ((uint64_t)offset > limit ||
             (uint64_t)len > limit - (uint64_t)offset)) {
            xerr_set(err, "embedded ISO exceeds the configured size limit");
            goto fail;
        }
        if (xpwrite_full(fd, buf, len, (uint64_t)offset, err) != 0)
            goto fail;
        if ((uint64_t)offset + len > max_end)
            max_end = (uint64_t)offset + len;
        /*
         * Never report 100% from the loop.  The final line is emitted once,
         * after the data has been fully read and validated, so the last
         * visible update is always the actual completed byte count.
         */
        if (!(size_known && max_end >= total)) {
            char got[32];

            if (size_known) {
                char totalbuf[32];
                unsigned int pct = (unsigned int)
                    (((double)max_end * 100.0) / (double)total);

                if (pct > 100)
                    pct = 100;
                if (first_tick) {
                    progress_tick_now(ctx->progress,
                                      "Spooling %s: %s / %s (%u%%)",
                                      member_path,
                                      format_size(max_end, got, sizeof(got)),
                                      format_size(total, totalbuf,
                                                  sizeof(totalbuf)),
                                      pct);
                } else {
                    progress_tick(ctx->progress,
                                  "Spooling %s: %s / %s (%u%%)", member_path,
                                  format_size(max_end, got, sizeof(got)),
                                  format_size(total, totalbuf,
                                              sizeof(totalbuf)),
                                  pct);
                }
            } else if (first_tick) {
                progress_tick_now(ctx->progress, "Spooling %s: %s",
                                  member_path,
                                  format_size(max_end, got, sizeof(got)));
            } else {
                progress_tick(ctx->progress, "Spooling %s: %s", member_path,
                              format_size(max_end, got, sizeof(got)));
            }
            first_tick = false;
        }
        if (g_interrupted) {
            xerr_set(err, "interrupted");
            goto fail;
        }
    }
    if (size_known && max_end != total) {
        xerr_set(err, "archive member is truncated (expected %lld bytes, got "
                      "%llu)",
                 (long long)declared, (unsigned long long)max_end);
        goto fail;
    }
    if (ftruncate(fd, (off_t)max_end) != 0) {
        xerr_set(err, "cannot finalize temporary ISO: %s", strerror(errno));
        goto fail;
    }
    {
        char got[32];

        if (size_known && total == 0) {
            progress_op_complete(ctx->progress, true,
                                 "Spooling %s: %s (100%%)", member_path,
                                 format_size(max_end, got, sizeof(got)));
        } else if (size_known) {
            char totalbuf[32];

            progress_op_complete(ctx->progress, true,
                                 "Spooling %s: %s / %s (100%%)", member_path,
                                 format_size(max_end, got, sizeof(got)),
                                 format_size(total, totalbuf,
                                             sizeof(totalbuf)));
        } else {
            progress_op_complete(ctx->progress, true,
                                 "Spooling %s: %s (done)", member_path,
                                 format_size(max_end, got, sizeof(got)));
        }
    }
    progress_finish(ctx->progress);
    *fd_out = fd;
    *size_out = max_end;
    return 0;
fail:
    progress_op_abort(ctx->progress);
    progress_finish(ctx->progress);
    close(fd);
    return -1;
}

static int extract_archived_isos(const Candidate *candidate,
                                 const ArchiveInfo *info,
                                 const ExtractCtx *ctx, Stats *stats,
                                 XErr *err)
{
    struct archive *a;
    struct archive_entry *entry;
    bool any_failed = false;
    unsigned int processed = 0;

    a = open_archive(candidate, err);
    if (a == NULL)
        return -1;
    for (;;) {
        int rc = archive_read_next_header(a, &entry);
        const char *raw;
        char norm[XU_MAX_PATH];
        char name[XU_MAX_NAME + 1];
        int fd;
        uint64_t size;
        int erc;

        if (rc == ARCHIVE_EOF)
            break;
        if (rc != ARCHIVE_OK) {
            set_archive_error(err, a, "cannot read archive entry");
            any_failed = true;
            break;
        }
        if (archive_entry_filetype(entry) != AE_IFREG)
            continue;
        raw = entry_path(entry);
        if (raw == NULL)
            continue;
        if (!normalize_path(raw, norm, sizeof(norm), err)) {
            any_failed = true;
            break;
        }
        if (!archive_path_is_iso(norm))
            continue;
        if (g_interrupted) {
            xerr_set(err, "interrupted");
            any_failed = true;
            break;
        }
        {
            la_int64_t declared = archive_entry_size(entry);
            bool size_set = archive_entry_size_is_set(entry);
            char sizebuf[32];

            if (size_set && declared >= 0) {
                progress_note(ctx->progress, "Spooling %s (%s) ...", norm,
                              format_size((uint64_t)declared, sizebuf,
                                          sizeof(sizebuf)));
            } else {
                progress_note(ctx->progress, "Spooling %s ...", norm);
            }
        }
        if (spool_entry(a, entry, ctx, norm, &fd, &size, err) != 0) {
            any_failed = true;
            break;
        }
        if (name_from_member(norm, name, sizeof(name), err) != 0) {
            close(fd);
            any_failed = true;
            break;
        }
        {
            char sizebuf[32];

            progress_note(ctx->progress, "Extracting %s -> %s (%s) ...", norm,
                          name,
                          format_size(size, sizebuf, sizeof(sizebuf)));
        }
        erc = extract_iso_fd(fd, size, name, ctx, err);
        close(fd);
        processed++;
        if (erc == 0) {
            stats->ok++;
        } else if (erc == 1) {
            stats->skipped++;
        } else {
            stats->failed++;
            any_failed = true;
            fprintf(stderr, "error: %s: %s\n", norm, err->msg);
            xerr_clear(err);
        }
    }
    archive_read_free(a);
    if (processed == 0 && !any_failed) {
        xerr_set(err, "archive contains no extractable ISO images");
        return -1;
    }
    if (any_failed)
        return -1;
    (void)info;
    return 0;
}

static const char *apply_strip(const char *path, const char *root)
{
    size_t rlen = strlen(root);

    if (rlen == 0 || strncmp(path, root, rlen) != 0)
        return path;
    if (path[rlen] == '/')
        return path + rlen + 1;
    if (path[rlen] == '\0')
        return "";
    return path;
}

static int write_loose_file(struct archive *a, struct archive_entry *entry,
                            Dest *dest, const char *path,
                            const ExtractCtx *ctx, uint64_t *written,
                            XErr *err)
{
    int fd;
    uint64_t max_end = 0;
    la_int64_t declared = archive_entry_size(entry);
    bool size_set = archive_entry_size_is_set(entry);
    bool size_known = size_set && declared >= 0;
    uint64_t total = size_known ? (uint64_t)declared : 0;

    if (dest_create_file(dest, path, &fd, err) != 0)
        return -1;
    progress_op_begin(ctx->progress);
    for (;;) {
        const void *buf = NULL;
        size_t len = 0;
        la_int64_t offset = 0;
        int rc = archive_read_data_block(a, &buf, &len, &offset);

        if (rc == ARCHIVE_EOF)
            break;
        if (rc != ARCHIVE_OK) {
            set_archive_error(err, a, "cannot read archive file data");
            goto fail;
        }
        if (offset < 0) {
            xerr_set(err, "archive file has a negative data offset");
            goto fail;
        }
        if (len == 0)
            continue;
        if (ctx->max_total_bytes != 0 &&
            (*written > ctx->max_total_bytes ||
             (uint64_t)offset > ctx->max_total_bytes - *written ||
             (uint64_t)len >
                 ctx->max_total_bytes - *written - (uint64_t)offset)) {
            xerr_set(err, "extracted data exceeds the configured size limit");
            goto fail;
        }
        if (xpwrite_full(fd, buf, len, (uint64_t)offset, err) != 0)
            goto fail;
        if ((uint64_t)offset + len > max_end)
            max_end = (uint64_t)offset + len;
        /*
         * Keep the final 100% line out of the loop so it is emitted exactly
         * once, after the data has been validated.
         */
        if (!(size_known && max_end >= total)) {
            char got[32];

            if (size_known) {
                char totalbuf[32];
                unsigned int pct = (unsigned int)
                    (((double)max_end * 100.0) / (double)total);

                if (pct > 100)
                    pct = 100;
                progress_tick(ctx->progress,
                              "Extracting %s: %s / %s (%u%%)", path,
                              format_size(max_end, got, sizeof(got)),
                              format_size(total, totalbuf, sizeof(totalbuf)),
                              pct);
            } else {
                progress_tick(ctx->progress, "Extracting %s: %s", path,
                              format_size(max_end, got, sizeof(got)));
            }
        }
        if (g_interrupted) {
            xerr_set(err, "interrupted");
            goto fail;
        }
    }
    if (size_known && max_end != total) {
        xerr_set(err, "archive member is truncated (expected %lld bytes, "
                      "got %llu)",
                 (long long)declared, (unsigned long long)max_end);
        goto fail;
    }
    if (ftruncate(fd, (off_t)max_end) != 0) {
        xerr_set(err, "cannot finalize extracted file: %s", strerror(errno));
        goto fail;
    }
    dest_finish_file(fd);
    *written += max_end;
    {
        char got[32];

        if (size_known && total == 0) {
            progress_op_complete(ctx->progress, ctx->verbose,
                                 "Extracting %s: %s (100%%)", path,
                                 format_size(max_end, got, sizeof(got)));
        } else if (size_known) {
            char totalbuf[32];

            progress_op_complete(ctx->progress, ctx->verbose,
                                 "Extracting %s: %s / %s (100%%)", path,
                                 format_size(max_end, got, sizeof(got)),
                                 format_size(total, totalbuf,
                                             sizeof(totalbuf)));
        } else {
            progress_op_complete(ctx->progress, ctx->verbose,
                                 "Extracting %s: %s (done)", path,
                                 format_size(max_end, got, sizeof(got)));
        }
    }
    return 0;
fail:
    progress_op_abort(ctx->progress);
    progress_finish(ctx->progress);
    dest_finish_file(fd);
    return -1;
}

static int extract_loose(const Candidate *candidate, const ArchiveInfo *info,
                         const ExtractCtx *ctx, Stats *stats, XErr *err)
{
    struct archive *a;
    struct archive_entry *entry;
    Dest dest;
    DestResult dres;
    char name[XU_MAX_NAME + 1];
    uint64_t written = 0;
    unsigned int files = 0;
    int result = 0;

    if (name_from_archive(candidate->path, name, sizeof(name), err) != 0)
        return -1;
    dres = dest_open(ctx->parent_fd, name, ctx->existing, &dest, err);
    if (dres == DEST_SKIP) {
        stats->skipped++;
        return 0;
    }
    if (dres == DEST_FAILED)
        return -1;

    progress_note(ctx->progress, "Extracting archive %s -> %s ...",
                  candidate->path, name);
    a = open_archive(candidate, err);
    if (a == NULL) {
        progress_finish(ctx->progress);
        dest_cleanup(&dest);
        return -1;
    }

    for (;;) {
        int rc = archive_read_next_header(a, &entry);
        const char *raw;
        char norm[XU_MAX_PATH];
        const char *rel;
        mode_t type;

        if (rc == ARCHIVE_EOF)
            break;
        if (rc != ARCHIVE_OK) {
            set_archive_error(err, a, "cannot read archive entry");
            result = -1;
            break;
        }
        if (archive_entry_is_encrypted(entry)) {
            xerr_set(err, "archive is encrypted; encrypted archives are not "
                          "supported");
            result = -1;
            break;
        }
        raw = entry_path(entry);
        if (raw == NULL) {
            xerr_set(err, "archive contains an undecodable file name");
            result = -1;
            break;
        }
        if (!normalize_path(raw, norm, sizeof(norm), err)) {
            result = -1;
            break;
        }
        if (norm[0] == '\0')
            continue;
        if (info->strip_common &&
            strncmp(norm, info->common_root, strlen(info->common_root)) == 0) {
            rel = apply_strip(norm, info->common_root);
            if (rel[0] == '\0')
                continue;
        } else {
            rel = norm;
        }
        type = archive_entry_filetype(entry);
        if (type == AE_IFDIR) {
            if (dest_mkdir_p(&dest, rel, err) != 0) {
                result = -1;
                break;
            }
            continue;
        }
        if (type == AE_IFLNK || archive_entry_hardlink(entry) != NULL) {
            progress_note(ctx->progress, "warning: skipping link entry '%s'",
                          norm);
            continue;
        }
        if (type != AE_IFREG && type != 0) {
            progress_note(ctx->progress,
                          "warning: skipping special entry '%s'", norm);
            continue;
        }
        if (ctx->verbose)
            progress_note(ctx->progress, "  file  %s", rel);
        if (write_loose_file(a, entry, &dest, rel, ctx, &written, err) != 0) {
            result = -1;
            break;
        }
        files++;
    }
    progress_finish(ctx->progress);
    archive_read_free(a);
    if (result == 0 && files == 0) {
        xerr_set(err, "archive contains no extractable regular files");
        result = -1;
    }
    if (result != 0) {
        dest_cleanup(&dest);
        return -1;
    }
    dest_commit(&dest);
    stats->ok++;
    return 0;
}

int archive_extract(const Candidate *candidate, const ExtractCtx *ctx,
                    Stats *stats, XErr *err)
{
    ArchiveInfo info;
    int rc;

    progress_note(ctx->progress, "Inspecting archive %s ...", candidate->path);
    if (archive_inspect(candidate, &info, ctx->progress, err) != 0)
        return -1;
    if (ctx->verbose && !ctx->quiet) {
        progress_note(ctx->progress,
                      "Archive %s contains %zu embedded ISO image(s)%s.",
                      candidate->path, info.n_iso,
                      info.n_iso == 0 && info.has_loose
                          ? " and loose files" : "");
    }
    if (info.n_iso > 0) {
        rc = extract_archived_isos(candidate, &info, ctx, stats, err);
    } else if (info.has_loose) {
        rc = extract_loose(candidate, &info, ctx, stats, err);
    } else {
        xerr_set(err, "archive contains no extractable files");
        rc = -1;
    }
    archive_info_free(&info);
    return rc;
}