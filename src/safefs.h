#ifndef XU_SAFEFS_H
#define XU_SAFEFS_H

#include <stdbool.h>
#include <sys/types.h>

#include "util.h"

typedef enum {
    EXIST_ERROR = 0,
    EXIST_SKIP,
    EXIST_SUFFIX
} ExistPolicy;

typedef enum {
    DEST_OK = 0,
    DEST_SKIP = 1,
    DEST_FAILED = -1
} DestResult;

typedef struct {
    int parent_fd;
    char name[XU_MAX_NAME + 1];
    int root_fd;
    bool created;
} Dest;

/* Open the output parent directory (trusted, user-supplied path). */
int dest_parent_open(const char *path, int *fd_out, XErr *err);

/*
 * Create the per-game output directory. The parent fd remains owned by the
 * caller. On DEST_SKIP, out is zeroed and no directory is created.
 */
DestResult dest_open(int parent_fd, const char *name, ExistPolicy policy,
                     Dest *out, XErr *err);

/* Create all directories in relpath below the destination root. */
int dest_mkdir_p(Dest *dest, const char *relpath, XErr *err);

/* Create one regular file with O_EXCL and return its descriptor. */
int dest_create_file(Dest *dest, const char *relpath, int *fd_out, XErr *err);

/* Close a completed file descriptor. */
void dest_finish_file(int fd);

/* Remove everything this run created for dest (never pre-existing data). */
void dest_cleanup(Dest *dest);

/* Close descriptors and keep the extracted tree. */
void dest_commit(Dest *dest);

/* Validate an already-sanitized relative path. Does not modify it. */
bool dest_path_valid(const char *relpath, XErr *err);

#endif