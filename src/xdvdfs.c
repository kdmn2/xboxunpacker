#include "xdvdfs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define XISO_SECTOR 2048u
#define XISO_MAGIC "MICROSOFT*XBOX*MEDIA"
#define XISO_MAGIC_LEN 20u
#define XISO_VD_OFFSET 0x10000u

#define XISO_MAX_DIR_TABLE (256ull * 1024ull * 1024ull)
#define XISO_MAX_TOTAL_TABLES (512ull * 1024ull * 1024ull)
#define XISO_MAX_ENTRIES 2000000ull
#define XISO_MAX_DEPTH 128u

struct Xdvdfs {
    int fd;
    uint64_t size;
    uint64_t base;
    uint32_t root_sector;
    uint32_t root_size;
};

typedef struct {
    Xdvdfs *xdvdfs;
    XdvdfsVisit visit;
    void *ctx;
    uint64_t entries;
    uint64_t table_bytes;
    uint32_t *dir_sectors;
    size_t dir_count;
    size_t dir_cap;
} WalkState;

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int try_base(int fd, uint64_t image_size, uint64_t base,
                    uint64_t *base_out, XErr *err)
{
    uint8_t vd[XISO_SECTOR];
    uint32_t root_sector;
    uint32_t root_size;
    uint64_t root_off;

    if (base > image_size)
        return 0;
    if (image_size - base < (uint64_t)XISO_VD_OFFSET + XISO_SECTOR)
        return 0;
    if (xread_full(fd, vd, sizeof(vd), base + XISO_VD_OFFSET, err) != 0)
        return -1;
    if (memcmp(vd, XISO_MAGIC, XISO_MAGIC_LEN) != 0)
        return 0;
    if (memcmp(vd + (XISO_SECTOR - XISO_MAGIC_LEN), XISO_MAGIC,
               XISO_MAGIC_LEN) != 0) {
        xerr_set(err,
                 "image has an XDVDFS volume signature at 0x%llx but the "
                 "closing signature is missing",
                 (unsigned long long)base);
        return -1;
    }
    root_sector = le32(vd + 0x14);
    root_size = le32(vd + 0x18);
    if (root_size == 0) {
        xerr_set(err, "XDVDFS image at 0x%llx has an empty root directory",
                 (unsigned long long)base);
        return -1;
    }
    if (root_size > XISO_MAX_DIR_TABLE) {
        xerr_set(err, "XDVDFS root directory is unreasonably large (%u bytes)",
                 root_size);
        return -1;
    }
    if ((uint64_t)root_sector > (UINT64_MAX - base) / XISO_SECTOR) {
        xerr_set(err, "XDVDFS root directory sector overflows");
        return -1;
    }
    root_off = base + (uint64_t)root_sector * XISO_SECTOR;
    if (root_off < base || root_off > image_size ||
        root_size > image_size - root_off) {
        xerr_set(err,
                 "XDVDFS root directory (sector %u, %u bytes) lies outside "
                 "the image",
                 root_sector, root_size);
        return -1;
    }
    *base_out = base;
    return 1;
}

static bool looks_like_iso9660(int fd, uint64_t image_size)
{
    uint8_t pvd[8];

    if (image_size < 0x8006)
        return false;
    if (xread_full(fd, pvd, sizeof(pvd), 0x8000, NULL) != 0)
        return false;
    return memcmp(pvd + 1, "CD001", 5) == 0;
}

static int scan_for_base(int fd, uint64_t image_size, uint64_t *base_out,
                         XErr *err)
{
    const size_t chunk = 1024u * 1024u;
    uint8_t *buf;
    uint64_t limit;
    uint64_t pos;
    int result = 0;

    if (image_size < (uint64_t)XISO_VD_OFFSET + XISO_SECTOR)
        return 0;
    limit = image_size;
    if (limit > (uint64_t)XISO_VD_OFFSET + 1024ull * 1024ull * 1024ull)
        limit = (uint64_t)XISO_VD_OFFSET + 1024ull * 1024ull * 1024ull;

    buf = xmalloc(chunk + XISO_SECTOR);
    pos = XISO_VD_OFFSET;
    while (pos + XISO_SECTOR <= limit) {
        size_t want = chunk + XISO_SECTOR;
        size_t k;

        if ((uint64_t)want > limit - pos)
            want = (size_t)(limit - pos);
        if (xread_full(fd, buf, want, pos, err) != 0) {
            result = -1;
            break;
        }
        for (k = 0; k + XISO_SECTOR <= want; k += XISO_SECTOR) {
            uint64_t off = pos + k;
            uint64_t base;

            if (memcmp(buf + k, XISO_MAGIC, XISO_MAGIC_LEN) != 0)
                continue;
            if (memcmp(buf + k + (XISO_SECTOR - XISO_MAGIC_LEN), XISO_MAGIC,
                       XISO_MAGIC_LEN) != 0)
                continue;
            if (off < XISO_VD_OFFSET)
                continue;
            base = off - XISO_VD_OFFSET;
            result = try_base(fd, image_size, base, base_out, err);
            if (result != 0)
                goto done;
        }
        pos += chunk;
    }
done:
    free(buf);
    return result;
}

int xdvdfs_open_fd(int fd, uint64_t image_size, Xdvdfs **out, XErr *err)
{
    static const uint64_t probes[] = {
        0ull, 0x0FD90000ull, 0x02080000ull, 0x18300000ull
    };
    uint64_t base = 0;
    uint64_t found = 0;
    size_t i;
    int rc = 0;
    int dupfd;
    Xdvdfs *x;

    *out = NULL;
    if (image_size < (uint64_t)XISO_VD_OFFSET + XISO_SECTOR) {
        xerr_set(err, "file is too small to be an Xbox disc image");
        return -1;
    }
    for (i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        rc = try_base(fd, image_size, probes[i], &found, err);
        if (rc < 0)
            return -1;
        if (rc > 0)
            break;
    }
    if (rc == 0) {
        rc = scan_for_base(fd, image_size, &found, err);
        if (rc < 0)
            return -1;
    }
    if (rc == 0) {
        if (looks_like_iso9660(fd, image_size)) {
            xerr_set(err,
                     "this is an ISO 9660 image, not an Xbox XDVDFS image");
        } else {
            xerr_set(err,
                     "no Xbox XDVDFS volume signature found (supported bases: "
                     "0x0, 0xFD90000, 0x2080000, 0x18300000)");
        }
        return -1;
    }

    dupfd = dup(fd);
    if (dupfd < 0) {
        xerr_set(err, "cannot duplicate image descriptor: %s",
                 strerror(errno));
        return -1;
    }
    x = xcalloc(1, sizeof(*x));
    x->fd = dupfd;
    x->size = image_size;
    x->base = found;

    {
        uint8_t vd[XISO_SECTOR];
        if (xread_full(x->fd, vd, sizeof(vd), x->base + XISO_VD_OFFSET, err) !=
            0) {
            close(dupfd);
            free(x);
            return -1;
        }
        x->root_sector = le32(vd + 0x14);
        x->root_size = le32(vd + 0x18);
    }
    *out = x;
    (void)base;
    return 0;
}

static bool visited_dir(WalkState *w, uint32_t sector)
{
    size_t i;

    for (i = 0; i < w->dir_count; i++) {
        if (w->dir_sectors[i] == sector)
            return true;
    }
    if (w->dir_count == w->dir_cap) {
        size_t ncap = w->dir_cap == 0 ? 32 : w->dir_cap * 2;
        if (ncap > 1000000)
            return true;
        w->dir_sectors = xrealloc(w->dir_sectors,
                                  ncap * sizeof(w->dir_sectors[0]));
        w->dir_cap = ncap;
    }
    w->dir_sectors[w->dir_count++] = sector;
    return false;
}

static bool image_name_valid(const uint8_t *name, size_t len, XErr *err)
{
    size_t i;

    if (len == 0) {
        xerr_set(err, "XDVDFS directory contains an empty file name");
        return false;
    }
    if (len > XU_MAX_COMPONENT) {
        xerr_set(err, "XDVDFS file name is longer than %u bytes",
                 (unsigned)XU_MAX_COMPONENT);
        return false;
    }
    if ((len == 1 && name[0] == '.') ||
        (len == 2 && name[0] == '.' && name[1] == '.')) {
        xerr_set(err, "XDVDFS directory contains a '%s' name",
                 len == 1 ? "." : "..");
        return false;
    }
    for (i = 0; i < len; i++) {
        uint8_t c = name[i];
        if (c == '/' || c == '\\' || c == 0 || c < 0x20 || c == 0x7F) {
            xerr_set(err, "XDVDFS directory contains an unsafe file name");
            return false;
        }
    }
    return true;
}

static void push_offset(uint32_t **stack, size_t *count, size_t *cap,
                        uint32_t value)
{
    if (*count == *cap) {
        size_t ncap = *cap == 0 ? 64 : *cap * 2;
        *stack = xrealloc(*stack, ncap * sizeof((*stack)[0]));
        *cap = ncap;
    }
    (*stack)[(*count)++] = value;
}

static int walk_dir(WalkState *w, uint32_t sector, uint32_t size,
                    const char *parent_path, unsigned int depth, XErr *err);

static int process_entry(WalkState *w, const uint8_t *table, uint32_t table_size,
                         uint32_t off, const char *parent_path,
                         unsigned int depth, uint16_t *left_out,
                         uint16_t *right_out, XErr *err)
{
    uint16_t left;
    uint16_t right;
    uint32_t sector;
    uint32_t fsize;
    uint8_t attrs;
    uint8_t nlen;
    char path[XU_MAX_PATH];
    size_t plen;
    XdvdfsItem item;

    if (off + 14u > table_size) {
        xerr_set(err, "XDVDFS directory entry lies outside its table");
        return -1;
    }
    left = le16(table + off);
    right = le16(table + off + 2);
    sector = le32(table + off + 4);
    fsize = le32(table + off + 8);
    attrs = table[off + 12];
    nlen = table[off + 13];
    if ((uint32_t)nlen + 14u > table_size - off) {
        xerr_set(err, "XDVDFS directory entry name is out of range");
        return -1;
    }
    if (!image_name_valid(table + off + 14, nlen, err))
        return -1;

    plen = strlen(parent_path);
    if (plen + (plen > 0 ? 1u : 0u) + nlen + 1u > sizeof(path)) {
        xerr_set(err, "XDVDFS path is too long");
        return -1;
    }
    memcpy(path, parent_path, plen);
    if (plen > 0)
        path[plen++] = '/';
    memcpy(path + plen, table + off + 14, nlen);
    path[plen + nlen] = '\0';

    if ((uint64_t)sector > (UINT64_MAX - w->xdvdfs->base) / XISO_SECTOR) {
        xerr_set(err, "XDVDFS sector number overflows");
        return -1;
    }
    item.path = path;
    item.offset = w->xdvdfs->base + (uint64_t)sector * XISO_SECTOR;
    item.size = fsize;
    item.is_dir = (attrs & 0x10u) != 0;

    if (item.offset < w->xdvdfs->base || item.offset > w->xdvdfs->size ||
        (uint64_t)fsize > w->xdvdfs->size - item.offset) {
        xerr_set(err, "XDVDFS entry '%s' points outside the image", path);
        return -1;
    }

    if (item.is_dir) {
        if (fsize > XISO_MAX_DIR_TABLE) {
            xerr_set(err, "XDVDFS directory '%s' is unreasonably large",
                     path);
            return -1;
        }
        if (w->visit(w->ctx, &item, err) != 0)
            return -1;
        if (fsize > 0) {
            if (depth + 1 > XISO_MAX_DEPTH) {
                xerr_set(err, "XDVDFS directory tree is too deep");
                return -1;
            }
            if (walk_dir(w, sector, fsize, path, depth + 1, err) != 0)
                return -1;
        }
    } else {
        if (w->visit(w->ctx, &item, err) != 0)
            return -1;
    }

    *left_out = left;
    *right_out = right;
    return 0;
}

static int walk_dir(WalkState *w, uint32_t sector, uint32_t size,
                    const char *parent_path, unsigned int depth, XErr *err)
{
    uint8_t *table;
    uint32_t *stack = NULL;
    size_t stack_count = 0;
    size_t stack_cap = 0;
    uint8_t *seen;
    size_t seen_size;
    uint64_t table_off;
    int rc = 0;

    if (size == 0)
        return 0;
    if (size > XISO_MAX_DIR_TABLE) {
        xerr_set(err, "XDVDFS directory table is too large");
        return -1;
    }
    if (w->table_bytes + size > XISO_MAX_TOTAL_TABLES) {
        xerr_set(err, "XDVDFS directory tables exceed the memory limit");
        return -1;
    }
    if ((uint64_t)sector > (UINT64_MAX - w->xdvdfs->base) / XISO_SECTOR) {
        xerr_set(err, "XDVDFS directory sector overflows");
        return -1;
    }
    table_off = w->xdvdfs->base + (uint64_t)sector * XISO_SECTOR;
    if (table_off < w->xdvdfs->base || table_off > w->xdvdfs->size ||
        size > w->xdvdfs->size - table_off) {
        xerr_set(err, "XDVDFS directory lies outside the image");
        return -1;
    }
    /*
     * XDVDFS represents an empty directory as a full sector of 0xFF padding.
     * The first field of the first entry is therefore the 0xFFFF null
     * pointer, which extract-xiso also treats as an empty directory.  Real
     * Xbox discs contain many of these (for example an empty
     * Assets/sound/dialog/dm7); parsing the padding as a directory entry
     * yields a bogus 0xFF-filled name and an out-of-image sector.
     */
    if (size >= 2) {
        uint8_t first[2];

        if (xread_full(w->xdvdfs->fd, first, sizeof(first), table_off, err) !=
            0)
            return -1;
        if (first[0] == 0xFF && first[1] == 0xFF)
            return 0;
    }
    if (visited_dir(w, sector)) {
        xerr_set(err, "XDVDFS directory cycle detected at sector %u", sector);
        return -1;
    }
    w->table_bytes += size;
    table = xmalloc(size);
    if (xread_full(w->xdvdfs->fd, table, size, table_off, err) != 0) {
        free(table);
        return -1;
    }
    seen_size = ((size_t)size / 4u + 7u) / 8u;
    seen = xcalloc(seen_size == 0 ? 1 : seen_size, 1);

    push_offset(&stack, &stack_count, &stack_cap, 0);
    while (stack_count > 0) {
        uint32_t off = stack[--stack_count];
        uint16_t left;
        uint16_t right;
        size_t bit;
        size_t byte;

        if ((off & 3u) != 0 || off + 14u > size) {
            xerr_set(err, "XDVDFS directory entry offset is invalid");
            rc = -1;
            break;
        }
        bit = (size_t)off / 4u;
        byte = bit / 8u;
        if ((seen[byte] & (uint8_t)(1u << (bit % 8u))) != 0)
            continue;
        seen[byte] |= (uint8_t)(1u << (bit % 8u));

        w->entries++;
        if (w->entries > XISO_MAX_ENTRIES) {
            xerr_set(err, "XDVDFS image contains too many entries");
            rc = -1;
            break;
        }
        if (process_entry(w, table, size, off, parent_path, depth, &left,
                          &right, err) != 0) {
            rc = -1;
            break;
        }
        if (right != 0 && right != 0xFFFF) {
            uint32_t child = (uint32_t)right * 4u;
            if (child + 14u > size) {
                xerr_set(err, "XDVDFS right child offset is out of range");
                rc = -1;
                break;
            }
            push_offset(&stack, &stack_count, &stack_cap, child);
        }
        if (left != 0 && left != 0xFFFF) {
            uint32_t child = (uint32_t)left * 4u;
            if (child + 14u > size) {
                xerr_set(err, "XDVDFS left child offset is out of range");
                rc = -1;
                break;
            }
            push_offset(&stack, &stack_count, &stack_cap, child);
        }
    }

    free(seen);
    free(stack);
    free(table);
    return rc;
}

int xdvdfs_walk(Xdvdfs *xdvdfs, XdvdfsVisit visit, void *ctx, XErr *err)
{
    WalkState state;

    memset(&state, 0, sizeof(state));
    state.xdvdfs = xdvdfs;
    state.visit = visit;
    state.ctx = ctx;
    state.entries = 0;
    state.table_bytes = 0;
    if (walk_dir(&state, xdvdfs->root_sector, xdvdfs->root_size, "", 0,
                 err) != 0) {
        free(state.dir_sectors);
        return -1;
    }
    free(state.dir_sectors);
    return 0;
}

uint64_t xdvdfs_base(const Xdvdfs *xdvdfs)
{
    return xdvdfs->base;
}

void xdvdfs_close(Xdvdfs *xdvdfs)
{
    if (xdvdfs == NULL)
        return;
    if (xdvdfs->fd >= 0)
        close(xdvdfs->fd);
    free(xdvdfs);
}