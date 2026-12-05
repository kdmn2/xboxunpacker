/*
 * Test helper: create ZIP and 7z archives from files on disk.
 *
 * Usage:
 *   mkarchive <zip|7z> <output> <archive-path> <input-file> [...]
 *
 * Each remaining argument pair adds one member. This deliberately uses only
 * libarchive's writer so the test suite has no external archiver dependency.
 */
#include <archive.h>
#include <archive_entry.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int write_member(struct archive *a, const char *member,
                        const char *file)
{
    struct stat st;
    struct archive_entry *entry;
    unsigned char buf[64 * 1024];
    int fd;
    int rc;

    fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "mkarchive: cannot open %s: %s\n", file,
                strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "mkarchive: %s is not a regular file\n", file);
        close(fd);
        return -1;
    }
    entry = archive_entry_new();
    if (entry == NULL) {
        close(fd);
        return -1;
    }
    archive_entry_set_pathname(entry, member);
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);
    archive_entry_set_size(entry, st.st_size);
    rc = archive_write_header(a, entry);
    if (rc != ARCHIVE_OK) {
        fprintf(stderr, "mkarchive: header %s: %s\n", member,
                archive_error_string(a));
        archive_entry_free(entry);
        close(fd);
        return -1;
    }
    for (;;) {
        ssize_t got = read(fd, buf, sizeof(buf));
        ssize_t done = 0;

        if (got == 0)
            break;
        if (got < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "mkarchive: read %s: %s\n", file,
                    strerror(errno));
            archive_entry_free(entry);
            close(fd);
            return -1;
        }
        while (done < got) {
            la_ssize_t wr = archive_write_data(a, buf + done,
                                               (size_t)(got - done));
            if (wr <= 0) {
                fprintf(stderr, "mkarchive: data %s: %s\n", member,
                        archive_error_string(a));
                archive_entry_free(entry);
                close(fd);
                return -1;
            }
            done += wr;
        }
    }
    archive_entry_free(entry);
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    struct archive *a;
    const char *format;
    const char *output;
    int i;
    int rc;

    if (argc < 5 || (argc - 3) % 2 != 0) {
        fprintf(stderr, "usage: mkarchive <zip|7z> <output> <member> <file> "
                        "[...]\n");
        return 2;
    }
    format = argv[1];
    output = argv[2];
    a = archive_write_new();
    if (a == NULL) {
        fputs("mkarchive: cannot allocate archive writer\n", stderr);
        return 1;
    }
    if (strcmp(format, "zip") == 0)
        rc = archive_write_set_format_zip(a);
    else if (strcmp(format, "7z") == 0)
        rc = archive_write_set_format_7zip(a);
    else {
        fprintf(stderr, "mkarchive: unsupported format %s\n", format);
        return 2;
    }
    if (rc != ARCHIVE_OK) {
        fprintf(stderr, "mkarchive: format: %s\n", archive_error_string(a));
        return 1;
    }
    archive_write_add_filter_none(a);
    if (strcmp(format, "zip") == 0)
        (void)archive_write_set_options(a, "zip:compression=store");
    if (archive_write_open_filename(a, output) != ARCHIVE_OK) {
        fprintf(stderr, "mkarchive: open %s: %s\n", output,
                archive_error_string(a));
        return 1;
    }
    for (i = 3; i + 1 < argc; i += 2) {
        if (write_member(a, argv[i], argv[i + 1]) != 0) {
            archive_write_free(a);
            return 1;
        }
    }
    if (archive_write_close(a) != ARCHIVE_OK) {
        fprintf(stderr, "mkarchive: close: %s\n", archive_error_string(a));
        archive_write_free(a);
        return 1;
    }
    archive_write_free(a);
    return 0;
}