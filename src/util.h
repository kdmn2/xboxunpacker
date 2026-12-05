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

/* Retrying I/O helpers. Return 0 on success, -1 on error/EINTR/interrupt. */
int xread_full(int fd, void *buf, size_t len, uint64_t offset, XErr *err);
int xwrite_full(int fd, const void *buf, size_t len, XErr *err);
int xpwrite_full(int fd, const void *buf, size_t len, uint64_t offset, XErr *err);

/* Create all components of a trusted path. */
int mkdir_p(const char *path, XErr *err);

#endif