#ifndef XU_NAME_H
#define XU_NAME_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

/* Derive a safe output directory name from an ISO file name. */
int name_from_iso(const char *path, char *out, size_t cap, XErr *err);

/* Derive a safe output directory name from an archive file name. */
int name_from_archive(const char *path, char *out, size_t cap, XErr *err);

/* Derive a safe output directory name from an ISO member path inside an archive. */
int name_from_member(const char *member, char *out, size_t cap, XErr *err);

/* Sanitize an arbitrary single path component into a safe directory name. */
int name_sanitize(const char *in, char *out, size_t cap, XErr *err);

/* Validate an archive/XDVDFS path component without changing it. */
bool name_component_valid(const char *comp, size_t len, XErr *err);

#endif