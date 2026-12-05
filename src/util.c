#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

volatile sig_atomic_t g_interrupted = 0;

void xerr_clear(XErr *err)
{
    if (err != NULL)
        err->msg[0] = '\0';
}

void xerr_set(XErr *err, const char *fmt, ...)
{
    va_list ap;

    if (err == NULL)
        return;
    va_start(ap, fmt);
    (void)vsnprintf(err->msg, sizeof(err->msg), fmt, ap);
    va_end(ap);
}

void *xmalloc(size_t size)
{
    void *ptr = malloc(size == 0 ? 1 : size);
    if (ptr == NULL) {
        fputs("xboxunpacker: out of memory\n", stderr);
        exit(1);
    }
    return ptr;
}

void *xcalloc(size_t count, size_t size)
{
    void *ptr = calloc(count == 0 ? 1 : count, size == 0 ? 1 : size);
    if (ptr == NULL) {
        fputs("xboxunpacker: out of memory\n", stderr);
        exit(1);
    }
    return ptr;
}

void *xrealloc(void *ptr, size_t size)
{
    void *out = realloc(ptr, size == 0 ? 1 : size);
    if (out == NULL) {
        fputs("xboxunpacker: out of memory\n", stderr);
        exit(1);
    }
    return out;
}

char *xstrdup(const char *str)
{
    size_t len;
    char *out;

    if (str == NULL)
        str = "";
    len = strlen(str);
    out = xmalloc(len + 1);
    memcpy(out, str, len + 1);
    return out;
}

bool str_ieq(const char *a, const char *b)
{
    unsigned char ca;
    unsigned char cb;

    if (a == NULL || b == NULL)
        return false;
    for (;;) {
        ca = (unsigned char)*a++;
        cb = (unsigned char)*b++;
        if (tolower(ca) != tolower(cb))
            return false;
        if (ca == '\0')
            return true;
    }
}

bool str_iendswith(const char *str, const char *suffix)
{
    size_t slen;
    size_t xlen;

    if (str == NULL || suffix == NULL)
        return false;
    slen = strlen(str);
    xlen = strlen(suffix);
    if (xlen > slen)
        return false;
    return str_ieq(str + slen - xlen, suffix);
}

const char *path_basename(const char *path)
{
    const char *slash;

    if (path == NULL)
        return "";
    slash = strrchr(path, '/');
    return slash == NULL ? path : slash + 1;
}

bool parse_uint64(const char *text, uint64_t *out)
{
    char *end = NULL;
    unsigned long long value;
    uint64_t multiplier = 1;

    if (text == NULL || *text == '\0' || *text == '-')
        return false;
    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || end == text)
        return false;
    if (*end != '\0') {
        if (end[1] != '\0')
            return false;
        switch (tolower((unsigned char)*end)) {
        case 'k':
            multiplier = 1024ULL;
            break;
        case 'm':
            multiplier = 1024ULL * 1024ULL;
            break;
        case 'g':
            multiplier = 1024ULL * 1024ULL * 1024ULL;
            break;
        case 't':
            multiplier = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
            break;
        default:
            return false;
        }
    }
    if (value > UINT64_MAX / multiplier)
        return false;
    *out = (uint64_t)value * multiplier;
    return true;
}

const char *format_size(uint64_t bytes, char *buf, size_t cap)
{
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double value = (double)bytes;
    size_t unit = 0;

    while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
        value /= 1024.0;
        unit++;
    }
    if (unit == 0)
        (void)snprintf(buf, cap, "%llu B", (unsigned long long)bytes);
    else
        (void)snprintf(buf, cap, "%.1f %s", value, units[unit]);
    return buf;
}

static double progress_now(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

static void progress_sanitize(char *text)
{
    unsigned char *p = (unsigned char *)text;

    while (*p != '\0') {
        if ((*p < 0x20 && *p != '\t') || *p == 0x7f)
            *p = '?';
        p++;
    }
}

static void progress_vemit(Progress *progress, bool force, const char *fmt,
                           va_list ap)
{
    char line[4096];
    double now;

    if (progress == NULL || !progress->enabled)
        return;
    now = progress_now();
    if (!force && now - progress->last_tick < progress->interval)
        return;
    progress->last_tick = now;
    (void)vsnprintf(line, sizeof(line), fmt, ap);
    progress_sanitize(line);
    if (progress->tty) {
        (void)fprintf(stderr, "\r%s\x1b[K", line);
        progress->line_active = true;
    } else {
        (void)fprintf(stderr, "%s\n", line);
    }
    progress->op_active = true;
    (void)fflush(stderr);
}

void progress_init(Progress *progress, bool quiet, bool verbose)
{
    const char *interval_env;
    double now = progress_now();

    memset(progress, 0, sizeof(*progress));
    progress->enabled = !quiet;
    progress->verbose = verbose;
    progress->tty = isatty(STDERR_FILENO) != 0;
    progress->started = now;
    progress->last_tick = now;
    progress->interval = 1.0;
    /*
     * Tests set XU_PROGRESS_INTERVAL_MS to observe intermediate ticks without
     * waiting for the normal one-second throttle.  This is not a user-facing
     * option and is ignored when it is not a valid non-negative integer.
     */
    interval_env = getenv("XU_PROGRESS_INTERVAL_MS");
    if (interval_env != NULL && interval_env[0] != '\0') {
        char *end = NULL;
        long ms = strtol(interval_env, &end, 10);

        if (end != interval_env && *end == '\0' && ms >= 0 && ms <= 3600000)
            progress->interval = (double)ms / 1000.0;
    }
}

void progress_note(Progress *progress, const char *fmt, ...)
{
    char line[4096];
    va_list ap;

    if (progress == NULL || !progress->enabled)
        return;
    if (progress->line_active) {
        (void)fputc('\n', stderr);
        progress->line_active = false;
    }
    va_start(ap, fmt);
    (void)vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    progress_sanitize(line);
    (void)fprintf(stderr, "%s\n", line);
    (void)fflush(stderr);
    /* A note counts as recent output; avoid an immediate duplicate tick. */
    progress->last_tick = progress_now();
}

void progress_tick(Progress *progress, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    progress_vemit(progress, false, fmt, ap);
    va_end(ap);
}

void progress_tick_now(Progress *progress, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    progress_vemit(progress, true, fmt, ap);
    va_end(ap);
}

void progress_op_begin(Progress *progress)
{
    if (progress != NULL)
        progress->op_active = false;
}

void progress_op_complete(Progress *progress, bool always, const char *fmt, ...)
{
    va_list ap;

    if (progress == NULL || !progress->enabled)
        return;
    if (!always && !progress->op_active)
        return;
    va_start(ap, fmt);
    progress_vemit(progress, true, fmt, ap);
    va_end(ap);
    progress->op_active = false;
}

void progress_op_abort(Progress *progress)
{
    if (progress != NULL)
        progress->op_active = false;
}

void progress_finish(Progress *progress)
{
    if (progress == NULL || !progress->enabled)
        return;
    if (progress->line_active) {
        (void)fputc('\n', stderr);
        progress->line_active = false;
        (void)fflush(stderr);
    }
    progress->op_active = false;
}

double progress_elapsed(const Progress *progress)
{
    if (progress == NULL)
        return 0.0;
    return progress_now() - progress->started;
}

static int io_error(XErr *err, const char *what)
{
    xerr_set(err, "%s: %s", what, strerror(errno));
    return -1;
}

int xread_full(int fd, void *buf, size_t len, uint64_t offset, XErr *err)
{
    size_t done = 0;

    while (done < len) {
        ssize_t got = pread(fd, (char *)buf + done, len - done,
                            (off_t)(offset + done));
        if (got < 0) {
            if (errno == EINTR) {
                if (g_interrupted) {
                    xerr_set(err, "interrupted");
                    return -1;
                }
                continue;
            }
            return io_error(err, "read");
        }
        if (got == 0) {
            xerr_set(err, "unexpected end of file");
            return -1;
        }
        done += (size_t)got;
    }
    return 0;
}

int xwrite_full(int fd, const void *buf, size_t len, XErr *err)
{
    size_t done = 0;

    while (done < len) {
        ssize_t wrote = write(fd, (const char *)buf + done, len - done);
        if (wrote < 0) {
            if (errno == EINTR) {
                if (g_interrupted) {
                    xerr_set(err, "interrupted");
                    return -1;
                }
                continue;
            }
            return io_error(err, "write");
        }
        if (wrote == 0) {
            xerr_set(err, "short write");
            return -1;
        }
        done += (size_t)wrote;
    }
    return 0;
}

int xpwrite_full(int fd, const void *buf, size_t len, uint64_t offset, XErr *err)
{
    size_t done = 0;

    while (done < len) {
        ssize_t wrote = pwrite(fd, (const char *)buf + done, len - done,
                               (off_t)(offset + done));
        if (wrote < 0) {
            if (errno == EINTR) {
                if (g_interrupted) {
                    xerr_set(err, "interrupted");
                    return -1;
                }
                continue;
            }
            return io_error(err, "write");
        }
        if (wrote == 0) {
            xerr_set(err, "short write");
            return -1;
        }
        done += (size_t)wrote;
    }
    return 0;
}

int mkdir_p(const char *path, XErr *err)
{
    char buf[XU_MAX_PATH];
    size_t len;
    size_t i;

    if (path == NULL || *path == '\0') {
        xerr_set(err, "empty directory path");
        return -1;
    }
    len = strlen(path);
    if (len >= sizeof(buf)) {
        xerr_set(err, "directory path is too long");
        return -1;
    }
    memcpy(buf, path, len + 1);
    while (len > 1 && buf[len - 1] == '/')
        buf[--len] = '\0';

    for (i = 1; i < len; i++) {
        if (buf[i] != '/')
            continue;
        buf[i] = '\0';
        if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
            xerr_set(err, "cannot create %s: %s", buf, strerror(errno));
            return -1;
        }
        buf[i] = '/';
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
        xerr_set(err, "cannot create %s: %s", buf, strerror(errno));
        return -1;
    }
    return 0;
}