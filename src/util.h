#ifndef XU_UTIL_H
#define XU_UTIL_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define XU_MAX_PATH 4096
#define XU_MAX_COMPONENT 255
#define XU_MAX_NAME 200
#define XU_IO_BUFFER (1024u * 1024u)

typedef struct {
    char msg[1024];
} XErr;

extern volatile sig_atomic_t g_interrupted;

void xerr_clear(XErr *err);
void xerr_set(XErr *err, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

void *xmalloc(size_t size);
void *xcalloc(size_t count, size_t size);
void *xrealloc(void *ptr, size_t size);
char *xstrdup(const char *str);

bool str_ieq(const char *a, const char *b);
bool str_iendswith(const char *str, const char *suffix);
const char *path_basename(const char *path);

/* Parse a decimal byte count with an optional K/M/G/T suffix. */
bool parse_uint64(const char *text, uint64_t *out);

/* Human-readable byte count. Buffer must be at least 32 bytes. */
const char *format_size(uint64_t bytes, char *buf, size_t cap);

/*
 * Lightweight progress reporting for long scans and extractions.
 *
 * All output goes to stderr.  Notes are immediate phase changes; ticks are
 * throttled to at most once per second.  When stderr is a terminal, ticks
 * update a single carriage-return line; otherwise each tick is a new line.
 * Control characters in messages are replaced so unusual file names cannot
 * inject terminal escapes.
 */
typedef struct {
    bool enabled;
    bool verbose;
    bool tty;
    bool line_active;
    bool op_active;
    double started;
    double last_tick;
    double interval;
} Progress;

void progress_init(Progress *progress, bool quiet, bool verbose);
void progress_note(Progress *progress, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
void progress_tick(Progress *progress, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
/* Like progress_tick(), but ignores the throttle interval. */
void progress_tick_now(Progress *progress, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
/*
 * Track one file or phase so its final state can be reported reliably.
 *
 * progress_op_begin() starts tracking.  progress_tick()/progress_tick_now()
 * mark the operation as having shown progress.  progress_op_complete() emits
 * a forced final line; when always is false it does so only if a tick was
 * shown, which avoids per-file spam for files that never displayed progress.
 * progress_op_abort() forgets the operation without printing a completion.
 */
void progress_op_begin(Progress *progress);
void progress_op_complete(Progress *progress, bool always, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
void progress_op_abort(Progress *progress);
void progress_finish(Progress *progress);
double progress_elapsed(const Progress *progress);

/* Retrying I/O helpers. Return 0 on success, -1 on error/EINTR/interrupt. */
int xread_full(int fd, void *buf, size_t len, uint64_t offset, XErr *err);
int xwrite_full(int fd, const void *buf, size_t len, XErr *err);
int xpwrite_full(int fd, const void *buf, size_t len, uint64_t offset, XErr *err);

/* Create all components of a trusted path. */
int mkdir_p(const char *path, XErr *err);

#endif