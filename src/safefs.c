#include "safefs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "name.h"

int dest_parent_open(const char *path, int *fd_out, XErr *err)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd < 0) {
        xerr_set(err, "cannot open output directory '%s': %s", path,
                 strerror(errno));
        return -1;
    }
    *fd_out = fd;
    return 0;
}

bool dest_path_valid(const char *relpath, XErr *err)
{
    size_t len;
    size_t i;
    size_t start;

    if (relpath == NULL || relpath[0] == '\0') {
        xerr_set(err, "empty path in archive");
        return false;
    }
    len = strlen(relpath);
    if (len >= XU_MAX_PATH) {
        xerr_set(err, "path in archive is too long (%zu bytes)", len);
        return false;
    }
    if (relpath[0] == '/') {
        xerr_set(err, "absolute path in archive: %s", relpath);
        return false;
    }
    if (relpath[len - 1] == '/') {
        xerr_set(err, "directory path has a trailing slash: %s", relpath);
        return false;
    }
    start = 0;
    for (i = 0; i <= len; i++) {
        if (i == len || relpath[i] == '/') {
            size_t clen = i - start;
            if (clen == 0) {
                xerr_set(err, "empty path component in archive: %s", relpath);
                return false;
            }
            if (!name_component_valid(relpath + start, clen, err))
                return false;
            start = i + 1;
        }
    }
    return true;
}

static int stat_name(int parent_fd, const char *name, struct stat *st)
{
    if (fstatat(parent_fd, name, st, AT_SYMLINK_NOFOLLOW) != 0)
        return -1;
    return 0;
}

static int choose_name(int parent_fd, const char *name, ExistPolicy policy,
                       char *out, size_t cap, bool *skip, XErr *err)
{
    struct stat st;
    unsigned int suffix;

    *skip = false;
    if (stat_name(parent_fd, name, &st) != 0) {
        if (errno == ENOENT) {
            int n = snprintf(out, cap, "%s", name);
            if (n < 0 || (size_t)n >= cap) {
                xerr_set(err, "output name is too long");
                return -1;
            }
            return 0;
        }
        xerr_set(err, "cannot inspect output name '%s': %s", name,
                 strerror(errno));
        return -1;
    }
    if (policy == EXIST_SKIP) {
        int n = snprintf(out, cap, "%s", name);
        if (n < 0 || (size_t)n >= cap) {
            xerr_set(err, "output name is too long");
            return -1;
        }
        *skip = true;
        return 0;
    }
    if (policy == EXIST_ERROR) {
        xerr_set(err, "output directory already exists: %s", name);
        return -1;
    }
    for (suffix = 2; suffix < 10000; suffix++) {
        int n = snprintf(out, cap, "%s (%u)", name, suffix);
        if (n < 0 || (size_t)n >= cap) {
            xerr_set(err, "output name is too long");
            return -1;
        }
        if (stat_name(parent_fd, out, &st) != 0) {
            if (errno == ENOENT)
                return 0;
            xerr_set(err, "cannot inspect output name '%s': %s", out,
                     strerror(errno));
            return -1;
        }
    }
    xerr_set(err, "too many existing output directories for '%s'", name);
    return -1;
}

DestResult dest_open(int parent_fd, const char *name, ExistPolicy policy,
                     Dest *out, XErr *err)
{
    char chosen[XU_MAX_NAME + 1];
    struct stat st;
    bool skip;
    int fd;

    memset(out, 0, sizeof(*out));
    out->root_fd = -1;
    out->parent_fd = parent_fd;

    if (!name_component_valid(name, strlen(name), err))
        return DEST_FAILED;
    if (choose_name(parent_fd, name, policy, chosen, sizeof(chosen), &skip,
                    err) != 0)
        return DEST_FAILED;
    if (skip)
        return DEST_SKIP;

    if (mkdirat(parent_fd, chosen, 0755) != 0) {
        if (errno == EEXIST && policy == EXIST_SUFFIX)
            return dest_open(parent_fd, name, policy, out, err);
        xerr_set(err, "cannot create output directory '%s': %s", chosen,
                 strerror(errno));
        return DEST_FAILED;
    }
    fd = openat(parent_fd, chosen, O_RDONLY | O_DIRECTORY | O_NOFOLLOW |
                                  O_CLOEXEC);
    if (fd < 0) {
        int saved = errno;
        (void)unlinkat(parent_fd, chosen, AT_REMOVEDIR);
        xerr_set(err, "cannot open output directory '%s': %s", chosen,
                 strerror(saved));
        return DEST_FAILED;
    }
    (void)snprintf(out->name, sizeof(out->name), "%s", chosen);
    out->root_fd = fd;
    out->created = true;
    (void)st;
    return DEST_OK;
}

static int open_or_create_dir(int parent_fd, const char *comp, int *fd_out,
                              XErr *err)
{
    int fd;

    if (mkdirat(parent_fd, comp, 0755) != 0 && errno != EEXIST) {
        xerr_set(err, "cannot create directory '%s': %s", comp,
                 strerror(errno));
        return -1;
    }
    fd = openat(parent_fd, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW |
                                  O_CLOEXEC);
    if (fd < 0) {
        if (errno == ELOOP || errno == ENOTDIR) {
            xerr_set(err,
                     "refusing to traverse non-directory or symlink '%s'",
                     comp);
        } else {
            xerr_set(err, "cannot open directory '%s': %s", comp,
                     strerror(errno));
        }
        return -1;
    }
    *fd_out = fd;
    return 0;
}

int dest_mkdir_p(Dest *dest, const char *relpath, XErr *err)
{
    char buf[XU_MAX_PATH];
    size_t len;
    char *p;
    int cur;
    int rc = 0;

    if (!dest_path_valid(relpath, err))
        return -1;
    len = strlen(relpath);
    if (len >= sizeof(buf)) {
        xerr_set(err, "path is too long");
        return -1;
    }
    memcpy(buf, relpath, len + 1);
    cur = dup(dest->root_fd);
    if (cur < 0) {
        xerr_set(err, "cannot duplicate output descriptor: %s",
                 strerror(errno));
        return -1;
    }
    p = buf;
    while (*p != '\0') {
        char *slash = strchr(p, '/');
        int next;

        if (slash != NULL)
            *slash = '\0';
        if (open_or_create_dir(cur, p, &next, err) != 0) {
            rc = -1;
            break;
        }
        close(cur);
        cur = next;
        if (slash == NULL)
            break;
        p = slash + 1;
    }
    close(cur);
    return rc;
}

static int open_parent_dir(Dest *dest, const char *relpath, char *leaf,
                           size_t leaf_cap, int *parent_out, XErr *err)
{
    char buf[XU_MAX_PATH];
    size_t len;
    char *slash;
    int cur;
    char *p;

    if (!dest_path_valid(relpath, err))
        return -1;
    len = strlen(relpath);
    if (len >= sizeof(buf)) {
        xerr_set(err, "path is too long");
        return -1;
    }
    memcpy(buf, relpath, len + 1);
    slash = strrchr(buf, '/');
    if (slash == NULL) {
        if (strlen(buf) + 1 > leaf_cap) {
            xerr_set(err, "path component is too long");
            return -1;
        }
        (void)snprintf(leaf, leaf_cap, "%s", buf);
        cur = dup(dest->root_fd);
        if (cur < 0) {
            xerr_set(err, "cannot duplicate output descriptor: %s",
                     strerror(errno));
            return -1;
        }
        *parent_out = cur;
        return 0;
    }
    *slash = '\0';
    if (strlen(slash + 1) + 1 > leaf_cap) {
        xerr_set(err, "path component is too long");
        return -1;
    }
    (void)snprintf(leaf, leaf_cap, "%s", slash + 1);

    cur = dup(dest->root_fd);
    if (cur < 0) {
        xerr_set(err, "cannot duplicate output descriptor: %s",
                 strerror(errno));
        return -1;
    }
    p = buf;
    while (*p != '\0') {
        char *next_slash = strchr(p, '/');
        int next;

        if (next_slash != NULL)
            *next_slash = '\0';
        if (open_or_create_dir(cur, p, &next, err) != 0) {
            close(cur);
            return -1;
        }
        close(cur);
        cur = next;
        if (next_slash == NULL)
            break;
        p = next_slash + 1;
    }
    *parent_out = cur;
    return 0;
}

int dest_create_file(Dest *dest, const char *relpath, int *fd_out, XErr *err)
{
    char leaf[XU_MAX_COMPONENT + 1];
    int parent_fd;
    int fd;

    if (open_parent_dir(dest, relpath, leaf, sizeof(leaf), &parent_fd, err) != 0)
        return -1;
    fd = openat(parent_fd, leaf, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW |
                                   O_CLOEXEC, 0644);
    if (fd < 0) {
        if (errno == EEXIST) {
            xerr_set(err, "refusing to overwrite existing file: %s", relpath);
        } else if (errno == ELOOP) {
            xerr_set(err, "refusing to follow symlink: %s", relpath);
        } else {
            xerr_set(err, "cannot create file '%s': %s", relpath,
                     strerror(errno));
        }
        close(parent_fd);
        return -1;
    }
    close(parent_fd);
    *fd_out = fd;
    return 0;
}

void dest_finish_file(int fd)
{
    if (fd >= 0)
        (void)close(fd);
}

static void remove_tree_fd(int fd)
{
    DIR *dir;
    struct dirent *ent;

    dir = fdopendir(fd);
    if (dir == NULL) {
        close(fd);
        return;
    }
    while ((ent = readdir(dir)) != NULL) {
        struct stat st;
        int dfd = dirfd(dir);

        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (fstatat(dfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dfd, ent->d_name, O_RDONLY | O_DIRECTORY |
                                                 O_NOFOLLOW | O_CLOEXEC);
            if (sub >= 0)
                remove_tree_fd(sub);
            (void)unlinkat(dfd, ent->d_name, AT_REMOVEDIR);
        } else {
            (void)unlinkat(dfd, ent->d_name, 0);
        }
    }
    closedir(dir);
}

void dest_cleanup(Dest *dest)
{
    if (dest == NULL || !dest->created)
        return;
    if (dest->root_fd >= 0) {
        int copy = dup(dest->root_fd);
        close(dest->root_fd);
        dest->root_fd = -1;
        if (copy >= 0)
            remove_tree_fd(copy);
    }
    (void)unlinkat(dest->parent_fd, dest->name, AT_REMOVEDIR);
    dest->created = false;
}

void dest_commit(Dest *dest)
{
    if (dest == NULL)
        return;
    if (dest->root_fd >= 0) {
        close(dest->root_fd);
        dest->root_fd = -1;
    }
    dest->created = false;
}