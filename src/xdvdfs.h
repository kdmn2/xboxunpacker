#ifndef XU_XDVDFS_H
#define XU_XDVDFS_H

#include <stdbool.h>
#include <stdint.h>

#include "util.h"

typedef struct Xdvdfs Xdvdfs;

typedef struct {
    const char *path;
    uint64_t offset; /* absolute byte offset in the image */
    uint64_t size;
    bool is_dir;
} XdvdfsItem;

/* Return 0 to continue, non-zero to abort (set err). */
typedef int (*XdvdfsVisit)(void *ctx, const XdvdfsItem *item, XErr *err);

/* Open an image. The descriptor is duplicated; the caller keeps ownership. */
int xdvdfs_open_fd(int fd, uint64_t image_size, Xdvdfs **out, XErr *err);

int xdvdfs_walk(Xdvdfs *xdvdfs, XdvdfsVisit visit, void *ctx, XErr *err);

uint64_t xdvdfs_base(const Xdvdfs *xdvdfs);

void xdvdfs_close(Xdvdfs *xdvdfs);

#endif