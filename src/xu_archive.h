#ifndef XU_ARCHIVE_H
#define XU_ARCHIVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app.h"
#include "scan.h"
#include "util.h"

typedef struct {
    char **iso_members;
    size_t n_iso;
    bool has_loose;
    char common_root[XU_MAX_COMPONENT + 1];
    bool strip_common;
    uint64_t total_size;
} ArchiveInfo;

int archive_inspect(const Candidate *candidate, ArchiveInfo *info,
                    Progress *progress, XErr *err);
void archive_info_free(ArchiveInfo *info);

int archive_extract(const Candidate *candidate, const ExtractCtx *ctx,
                    Stats *stats, XErr *err);

bool archive_path_is_iso(const char *path);

#endif