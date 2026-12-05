#include "extract.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "safefs.h"
#include "xdvdfs.h"

typedef struct {
    int image_fd;
    uint64_t image_size;
    Dest *dest;
    const ExtractCtx *ctx;
    const char *dest_name;
    uint64_t written;
    char *buffer;
} IsoWriteCtx;

static int write_file(IsoWriteCtx *w, const XdvdfsItem *item, XErr *err)
{
    uint64_t left = item->size;
    uint64_t offset = item->offset;
    uint64_t file_done = 0;
    int fd = -1;
    int rc = -1;

    if (w->ctx->max_total_bytes != 0 &&
        (w->written > w->ctx->max_total_bytes ||
         item->size > w->ctx->max_total_bytes - w->written)) {
        xerr_set(err, "extracted data exceeds the configured size limit");
        return -1;
    }
    if (dest_create_file(w->dest, item->path, &fd, err) != 0)
        return -1;
    progress_op_begin(w->ctx->progress);
    while (left > 0) {
        size_t want = left > XU_IO_BUFFER ? XU_IO_BUFFER : (size_t)left;
        if (xread_full(w->image_fd, w->buffer, want, offset, err) != 0)
            goto fail;
        if (xwrite_full(fd, w->buffer, want, err) != 0)
            goto fail;
        offset += want;
        left -= want;
        file_done += want;
        w->written += want;
        if (file_done < item->size) {
            char got[32];
            char total[32];
            unsigned int pct = (unsigned int)
                (((double)file_done * 100.0) / (double)item->size);

            if (pct > 100)
                pct = 100;
            progress_tick(w->ctx->progress,
                          "Extracting %s/%s: %s / %s (%u%%)",
                          w->dest_name, item->path,
                          format_size(file_done, got, sizeof(got)),
                          format_size(item->size, total, sizeof(total)),
                          pct);
        }
        if (g_interrupted) {
            xerr_set(err, "interrupted");
            goto fail;
        }
    }
    {
        char got[32];

        if (item->size == 0) {
            progress_op_complete(w->ctx->progress, w->ctx->verbose,
                                 "Extracting %s/%s: %s (100%%)",
                                 w->dest_name, item->path,
                                 format_size(file_done, got, sizeof(got)));
        } else {
            char total[32];

            progress_op_complete(w->ctx->progress, w->ctx->verbose,
                                 "Extracting %s/%s: %s / %s (100%%)",
                                 w->dest_name, item->path,
                                 format_size(file_done, got, sizeof(got)),
                                 format_size(item->size, total,
                                             sizeof(total)));
        }
    }
    rc = 0;
    goto done;
fail:
    progress_op_abort(w->ctx->progress);
done:
    dest_finish_file(fd);
    return rc;
}

static int iso_visit(void *opaque, const XdvdfsItem *item, XErr *err)
{
    IsoWriteCtx *w = opaque;

    if (g_interrupted) {
        xerr_set(err, "interrupted");
        return -1;
    }
    if (item->is_dir) {
        if (w->ctx->verbose)
            progress_note(w->ctx->progress, "  mkdir %s", item->path);
        return dest_mkdir_p(w->dest, item->path, err);
    }
    if (w->ctx->verbose)
        progress_note(w->ctx->progress, "  file  %s (%llu bytes)",
                      item->path, (unsigned long long)item->size);
    return write_file(w, item, err);
}

int extract_iso_fd(int fd, uint64_t image_size, const char *dest_name,
                   const ExtractCtx *ctx, XErr *err)
{
    Xdvdfs *image = NULL;
    Dest dest;
    DestResult dres;
    IsoWriteCtx write_ctx;
    int rc;

    if (xdvdfs_open_fd(fd, image_size, &image, err) != 0)
        return -1;

    dres = dest_open(ctx->parent_fd, dest_name, ctx->existing, &dest, err);
    if (dres == DEST_SKIP) {
        xdvdfs_close(image);
        return 1;
    }
    if (dres == DEST_FAILED) {
        xdvdfs_close(image);
        return -1;
    }

    memset(&write_ctx, 0, sizeof(write_ctx));
    write_ctx.image_fd = fd;
    write_ctx.image_size = image_size;
    write_ctx.dest = &dest;
    write_ctx.ctx = ctx;
    write_ctx.dest_name = dest_name;
    write_ctx.buffer = xmalloc(XU_IO_BUFFER);

    rc = xdvdfs_walk(image, iso_visit, &write_ctx, err);
    progress_finish(ctx->progress);

    free(write_ctx.buffer);
    xdvdfs_close(image);
    if (rc != 0) {
        dest_cleanup(&dest);
        return -1;
    }
    dest_commit(&dest);
    return 0;
}