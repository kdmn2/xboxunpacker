#ifndef XU_EXTRACT_H
#define XU_EXTRACT_H

#include <stdint.h>

#include "app.h"
#include "util.h"

/*
 * Extract an XDVDFS image into a new directory.
 * Returns 0 on success, 1 if the destination was skipped by policy, -1 on error.
 */
int extract_iso_fd(int fd, uint64_t image_size, const char *dest_name,
                   const ExtractCtx *ctx, XErr *err);

#endif