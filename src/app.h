#ifndef XU_APP_H
#define XU_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "safefs.h"
#include "util.h"

typedef struct {
    int parent_fd;
    const char *parent_path;
    const char *temp_dir;
    ExistPolicy existing;
    Progress *progress;
    bool verbose;
    bool quiet;
    uint64_t max_entries;
    uint64_t max_total_bytes;
} ExtractCtx;

typedef struct {
    unsigned int ok;
    unsigned int skipped;
    unsigned int failed;
} Stats;

#endif