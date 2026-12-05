#ifndef XU_SCAN_H
#define XU_SCAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util.h"

typedef enum {
    CAND_ISO = 0,
    CAND_ARCHIVE
} CandKind;

typedef struct {
    char *path;        /* primary file shown to the user */
    char **parts;      /* ordered archive volumes; one entry for a single file */
    size_t nparts;
    CandKind kind;
    uint64_t size;
    bool usable;
    char problem[512];
} Candidate;

typedef struct {
    Candidate *items;
    size_t count;
    size_t cap;
} CandidateList;

int scan_paths(char *const *paths, size_t npaths, bool recursive,
               CandidateList *out, XErr *err);
int scan_cwd(bool recursive, CandidateList *out, XErr *err);

void candidates_sort(CandidateList *list);
void candidates_free(CandidateList *list);

#endif