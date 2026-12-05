#include "scan.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SCAN_MAX_DEPTH 64

typedef struct {
    char **names;
    size_t count;
    size_t cap;
} NameList;

typedef struct {
    unsigned int num;
    const char *name;
} NumName;

static char *join_path(const char *dir, const char *name)
{
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    bool slash = dlen > 0 && dir[dlen - 1] != '/';
    char *out;

    if (dlen + nlen + 2 >= XU_MAX_PATH) {
        xerr_set(NULL, "path too long");
        return NULL;
    }
    out = xmalloc(dlen + nlen + (slash ? 2 : 1));
    memcpy(out, dir, dlen);
    if (slash)
        out[dlen++] = '/';
    memcpy(out + dlen, name, nlen + 1);
    return out;
}

static void names_free(NameList *list)
{
    size_t i;

    for (i = 0; i < list->count; i++)
        free(list->names[i]);
    free(list->names);
    memset(list, 0, sizeof(*list));
}

static void names_add(NameList *list, const char *name)
{
    if (list->count == list->cap) {
        size_t ncap = list->cap == 0 ? 64 : list->cap * 2;
        list->names = xrealloc(list->names,
                               ncap * sizeof(list->names[0]));
        list->cap = ncap;
    }
    list->names[list->count++] = xstrdup(name);
}

static int cmp_names(const void *a, const void *b)
{
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static int list_dir(const char *path, NameList *out)
{
    DIR *dir;
    struct dirent *ent;

    memset(out, 0, sizeof(*out));
    dir = opendir(path);
    if (dir == NULL) {
        fprintf(stderr, "warning: cannot read directory '%s': %s\n", path,
                strerror(errno));
        return -1;
    }
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        names_add(out, ent->d_name);
    }
    closedir(dir);
    qsort(out->names, out->count, sizeof(out->names[0]), cmp_names);
    return 0;
}

static void free_parts(char **parts, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++)
        free(parts[i]);
    free(parts);
}

static bool candidate_has_any_part(const CandidateList *list, char *const *parts,
                                   size_t n)
{
    size_t i;
    size_t j;
    size_t k;

    for (i = 0; i < list->count; i++) {
        for (j = 0; j < list->items[i].nparts; j++) {
            for (k = 0; k < n; k++) {
                if (strcmp(list->items[i].parts[j], parts[k]) == 0)
                    return true;
            }
        }
    }
    return false;
}

static void add_group(CandidateList *list, char **parts, size_t nparts,
                      CandKind kind, uint64_t size, bool usable,
                      const char *problem)
{
    Candidate *c;

    if (nparts == 0)
        return;
    if (candidate_has_any_part(list, parts, nparts)) {
        free_parts(parts, nparts);
        return;
    }
    if (list->count == list->cap) {
        size_t ncap = list->cap == 0 ? 16 : list->cap * 2;
        list->items = xrealloc(list->items, ncap * sizeof(list->items[0]));
        list->cap = ncap;
    }
    c = &list->items[list->count++];
    memset(c, 0, sizeof(*c));
    c->path = xstrdup(parts[0]);
    c->parts = parts;
    c->nparts = nparts;
    c->kind = kind;
    c->size = size;
    c->usable = usable;
    if (problem != NULL)
        (void)snprintf(c->problem, sizeof(c->problem), "%s", problem);
}

static void add_single(CandidateList *list, const char *path, CandKind kind,
                       uint64_t size, bool usable, const char *problem)
{
    char **parts = xcalloc(1, sizeof(parts[0]));

    parts[0] = xstrdup(path);
    add_group(list, parts, 1, kind, size, usable, problem);
}

static bool ci_equal_n(const char *a, const char *b, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return false;
    }
    return true;
}

static bool parse_digits(const char *s, size_t len, unsigned int *out)
{
    unsigned int value = 0;
    size_t i;

    if (len == 0 || len > 9)
        return false;
    for (i = 0; i < len; i++) {
        if (!isdigit((unsigned char)s[i]))
            return false;
        value = value * 10 + (unsigned int)(s[i] - '0');
    }
    *out = value;
    return true;
}

static bool match_part_rar(const char *name, char *prefix, size_t pcap,
                           unsigned int *num)
{
    const char *scan = name;

    while ((scan = strcasestr(scan, ".part")) != NULL) {
        const char *digits = scan + 5;
        const char *end = digits;
        size_t plen = (size_t)(scan - name);

        while (isdigit((unsigned char)*end))
            end++;
        if (end == digits || !str_iendswith(end, ".rar") || end[4] != '\0') {
            scan += 5;
            continue;
        }
        if (plen >= pcap)
            return false;
        memcpy(prefix, name, plen);
        prefix[plen] = '\0';
        return parse_digits(digits, (size_t)(end - digits), num);
    }
    return false;
}

static bool match_letter_number(const char *name, char *prefix, size_t pcap,
                                char *letter, unsigned int *num)
{
    size_t len = strlen(name);
    const char *tail;

    if (len < 4)
        return false;
    tail = name + len - 4;
    if (tail[0] != '.' || !isdigit((unsigned char)tail[2]) ||
        !isdigit((unsigned char)tail[3]))
        return false;
    if (tolower((unsigned char)tail[1]) != 'r' &&
        tolower((unsigned char)tail[1]) != 's' &&
        tolower((unsigned char)tail[1]) != 'z')
        return false;
    if (len - 4 >= pcap)
        return false;
    memcpy(prefix, name, len - 4);
    prefix[len - 4] = '\0';
    *letter = (char)tolower((unsigned char)tail[1]);
    *num = (unsigned int)(tail[2] - '0') * 10u +
           (unsigned int)(tail[3] - '0');
    return true;
}

static bool match_split_name(const char *name, const char *marker,
                             char *prefix, size_t pcap, unsigned int *num)
{
    const char *pos = name;
    size_t mlen = strlen(marker);

    while ((pos = strcasestr(pos, marker)) != NULL) {
        const char *digits = pos + mlen;
        const char *end = digits;
        size_t plen;

        while (isdigit((unsigned char)*end))
            end++;
        if (end != digits && *end == '\0') {
            plen = (size_t)(pos - name);
            if (plen >= pcap)
                return false;
            memcpy(prefix, name, plen);
            prefix[plen] = '\0';
            return parse_digits(digits, (size_t)(end - digits), num);
        }
        pos += 1;
    }
    return false;
}

static int cmp_numnames(const void *a, const void *b)
{
    const NumName *na = a;
    const NumName *nb = b;
    if (na->num < nb->num)
        return -1;
    if (na->num > nb->num)
        return 1;
    return 0;
}

static uint64_t file_size(const char *path)
{
    struct stat st;

    if (lstat(path, &st) != 0)
        return 0;
    return (uint64_t)st.st_size;
}

static char **make_parts(const char *dir, const NumName *items, size_t n,
                         uint64_t *size_out)
{
    char **parts = xcalloc(n, sizeof(parts[0]));
    uint64_t total = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        parts[i] = join_path(dir, items[i].name);
        if (parts[i] == NULL) {
            free_parts(parts, i);
            return NULL;
        }
        {
            uint64_t sz = file_size(parts[i]);
            if (UINT64_MAX - total < sz)
                total = UINT64_MAX;
            else
                total += sz;
        }
    }
    *size_out = total;
    return parts;
}

static void build_part_rar_group(const char *dir, const char *prefix,
                                 const NameList *names, CandidateList *list)
{
    NumName *items = xcalloc(names->count + 1, sizeof(items[0]));
    size_t count = 0;
    size_t i;
    char problem[512];
    bool usable = true;
    char **parts;
    uint64_t total = 0;

    for (i = 0; i < names->count; i++) {
        char p[512];
        unsigned int num;

        if (!match_part_rar(names->names[i], p, sizeof(p), &num))
            continue;
        if (strcmp(p, prefix) != 0)
            continue;
        items[count].num = num;
        items[count].name = names->names[i];
        count++;
    }
    if (count == 0) {
        free(items);
        return;
    }
    qsort(items, count, sizeof(items[0]), cmp_numnames);
    problem[0] = '\0';
    for (i = 0; i < count; i++) {
        if (i > 0 && items[i].num == items[i - 1].num) {
            (void)snprintf(problem, sizeof(problem),
                           "duplicate RAR volume number %u", items[i].num);
            usable = false;
            break;
        }
        if (i > 0 && items[i].num != items[i - 1].num + 1) {
            (void)snprintf(problem, sizeof(problem),
                           "missing RAR volume %u (found %u and %u)",
                           items[i - 1].num + 1, items[i - 1].num,
                           items[i].num);
            usable = false;
            break;
        }
    }
    if (usable && items[0].num != 1) {
        (void)snprintf(problem, sizeof(problem),
                       "missing first RAR volume (found part%u)",
                       items[0].num);
        usable = false;
    }
    parts = make_parts(dir, items, count, &total);
    if (parts != NULL)
        add_group(list, parts, count, CAND_ARCHIVE, total, usable, problem);
    free(items);
}

static void build_old_rar_group(const char *dir, const char *prefix,
                                const NameList *names, CandidateList *list)
{
    NumName *rs = xcalloc(names->count + 1, sizeof(rs[0]));
    NumName *ss = xcalloc(names->count + 1, sizeof(ss[0]));
    NumName *all;
    size_t nr = 0;
    size_t ns = 0;
    size_t i;
    bool have_base = false;
    const char *base_name = NULL;
    char problem[512];
    bool usable = true;
    char **parts;
    uint64_t total = 0;

    for (i = 0; i < names->count; i++) {
        const char *name = names->names[i];
        size_t len = strlen(name);
        char p[512];
        char letter;
        unsigned int num;

        if (len == strlen(prefix) + 4 && ci_equal_n(name, prefix, strlen(prefix)) &&
            str_iendswith(name, ".rar")) {
            have_base = true;
            base_name = name;
            continue;
        }
        if (!match_letter_number(name, p, sizeof(p), &letter, &num))
            continue;
        if (strcmp(p, prefix) != 0)
            continue;
        if (letter == 'r') {
            rs[nr].num = num;
            rs[nr].name = name;
            nr++;
        } else if (letter == 's') {
            ss[ns].num = num;
            ss[ns].name = name;
            ns++;
        }
    }
    qsort(rs, nr, sizeof(rs[0]), cmp_numnames);
    qsort(ss, ns, sizeof(ss[0]), cmp_numnames);
    problem[0] = '\0';
    if (!have_base) {
        (void)snprintf(problem, sizeof(problem),
                       "missing first RAR volume (%s.rar)", prefix);
        usable = false;
    }
    for (i = 0; i < nr; i++) {
        if (i > 0 && rs[i].num == rs[i - 1].num) {
            (void)snprintf(problem, sizeof(problem),
                           "duplicate RAR volume number .r%02u", rs[i].num);
            usable = false;
            break;
        }
        if (i > 0 && rs[i].num != rs[i - 1].num + 1) {
            (void)snprintf(problem, sizeof(problem),
                           "missing RAR volume .r%02u", rs[i - 1].num + 1);
            usable = false;
            break;
        }
    }
    if (usable && nr > 0 && rs[0].num != 0) {
        (void)snprintf(problem, sizeof(problem),
                       "missing RAR volume .r00");
        usable = false;
    }
    if (have_base || nr > 0 || ns > 0) {
        size_t total_n = (have_base ? 1u : 0u) + nr + ns;
        all = xcalloc(total_n == 0 ? 1 : total_n, sizeof(all[0]));
        {
            size_t k = 0;
            if (have_base) {
                all[k].num = 0;
                all[k].name = base_name;
                k++;
            }
            for (i = 0; i < nr; i++)
                all[k++] = rs[i];
            for (i = 0; i < ns; i++)
                all[k++] = ss[i];
            parts = make_parts(dir, all, total_n, &total);
            if (parts != NULL)
                add_group(list, parts, total_n, CAND_ARCHIVE, total, usable,
                          problem);
        }
        free(all);
    }
    free(rs);
    free(ss);
}

static bool has_companion(const NameList *names, const char *prefix,
                          const char *marker)
{
    size_t i;

    for (i = 0; i < names->count; i++) {
        char p[512];
        unsigned int num;

        if (!match_split_name(names->names[i], marker, p, sizeof(p), &num))
            continue;
        if (strcmp(p, prefix) == 0)
            return true;
    }
    return false;
}

static void build_split_group(const char *dir, const char *prefix,
                              const NameList *names, CandidateList *list,
                              const char *marker, const char *label,
                              bool require_one, CandKind kind)
{
    NumName *items = xcalloc(names->count + 1, sizeof(items[0]));
    size_t count = 0;
    size_t i;
    char problem[512];
    bool usable = false;
    char **parts;
    uint64_t total = 0;

    for (i = 0; i < names->count; i++) {
        char p[512];
        unsigned int num;

        if (!match_split_name(names->names[i], marker, p, sizeof(p), &num))
            continue;
        if (strcmp(p, prefix) != 0)
            continue;
        items[count].num = num;
        items[count].name = names->names[i];
        count++;
    }
    if (count == 0) {
        free(items);
        return;
    }
    qsort(items, count, sizeof(items[0]), cmp_numnames);
    (void)snprintf(problem, sizeof(problem), "%s", label);
    usable = false;
    for (i = 0; i < count; i++) {
        if (i > 0 && items[i].num != items[i - 1].num + 1) {
            usable = false;
            break;
        }
    }
    if (require_one && items[0].num != 1)
        usable = false;
    parts = make_parts(dir, items, count, &total);
    if (parts != NULL)
        add_group(list, parts, count, kind, total, usable, problem);
    free(items);
}

static bool is_iso_name(const char *name)
{
    return str_iendswith(name, ".iso") || str_iendswith(name, ".xiso");
}

static int sniff_kind(const char *path)
{
    unsigned char buf[8];
    int fd;
    ssize_t got;

    fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return 0;
    got = read(fd, buf, sizeof(buf));
    close(fd);
    if (got < 4)
        return 0;
    if (buf[0] == 'P' && buf[1] == 'K' &&
        ((buf[2] == 3 && buf[3] == 4) ||
         (buf[2] == 5 && buf[3] == 6) ||
         (buf[2] == 7 && buf[3] == 8)))
        return 1;
    if (got >= 6 && buf[0] == 0x37 && buf[1] == 0x7A && buf[2] == 0xBC &&
        buf[3] == 0xAF && buf[4] == 0x27 && buf[5] == 0x1C)
        return 2;
    if (got >= 7 && buf[0] == 'R' && buf[1] == 'a' && buf[2] == 'r' &&
        buf[3] == '!' && buf[4] == 0x1A && buf[5] == 0x07)
        return 3;
    return 0;
}

static void strip_ext(const char *name, const char *ext, char *out,
                      size_t cap)
{
    size_t len = strlen(name);
    size_t elen = strlen(ext);

    if (len >= elen && str_iendswith(name, ext) && len - elen < cap) {
        memcpy(out, name, len - elen);
        out[len - elen] = '\0';
    } else {
        (void)snprintf(out, cap, "%s", name);
    }
}

static void classify_one(const char *dir, const char *name,
                         const NameList *names, CandidateList *list)
{
    char prefix[512];
    char stem[512];
    unsigned int num;
    char letter;
    char *full;
    uint64_t size;
    int kind;

    if (match_part_rar(name, prefix, sizeof(prefix), &num)) {
        build_part_rar_group(dir, prefix, names, list);
        return;
    }
    if (match_letter_number(name, prefix, sizeof(prefix), &letter, &num)) {
        if (letter == 'r' || letter == 's') {
            build_old_rar_group(dir, prefix, names, list);
            return;
        }
        if (letter == 'z') {
            build_split_group(dir, prefix, names, list, ".z",
                              "split ZIP archives are not supported", true,
                              CAND_ARCHIVE);
            return;
        }
    }
    if (match_split_name(name, ".7z.", prefix, sizeof(prefix), &num)) {
        build_split_group(dir, prefix, names, list, ".7z.",
                          "split 7z archives are not supported", true,
                          CAND_ARCHIVE);
        return;
    }
    if (match_split_name(name, ".zip.", prefix, sizeof(prefix), &num)) {
        build_split_group(dir, prefix, names, list, ".zip.",
                          "split ZIP archives are not supported", true,
                          CAND_ARCHIVE);
        return;
    }
    if (str_iendswith(name, ".rar")) {
        strip_ext(name, ".rar", stem, sizeof(stem));
        build_old_rar_group(dir, stem, names, list);
        return;
    }
    if (str_iendswith(name, ".zip")) {
        strip_ext(name, ".zip", stem, sizeof(stem));
        if (has_companion(names, stem, ".z")) {
            build_split_group(dir, stem, names, list, ".z",
                              "split ZIP archives are not supported", true,
                              CAND_ARCHIVE);
            return;
        }
        full = join_path(dir, name);
        if (full != NULL) {
            size = file_size(full);
            add_single(list, full, CAND_ARCHIVE, size, true, NULL);
            free(full);
        }
        return;
    }
    if (str_iendswith(name, ".7z")) {
        strip_ext(name, ".7z", stem, sizeof(stem));
        if (has_companion(names, stem, ".7z.")) {
            build_split_group(dir, stem, names, list, ".7z.",
                              "split 7z archives are not supported", true,
                              CAND_ARCHIVE);
            return;
        }
        full = join_path(dir, name);
        if (full != NULL) {
            size = file_size(full);
            add_single(list, full, CAND_ARCHIVE, size, true, NULL);
            free(full);
        }
        return;
    }
    if (is_iso_name(name)) {
        full = join_path(dir, name);
        if (full != NULL) {
            size = file_size(full);
            add_single(list, full, CAND_ISO, size, true, NULL);
            free(full);
        }
        return;
    }
    full = join_path(dir, name);
    if (full == NULL)
        return;
    kind = sniff_kind(full);
    if (kind != 0) {
        size = file_size(full);
        add_single(list, full, CAND_ARCHIVE, size, true, NULL);
    }
    free(full);
}

static void scan_walk_dir(const char *dirpath, unsigned int depth,
                          bool recursive, CandidateList *list)
{
    NameList names;
    size_t i;

    if (depth > SCAN_MAX_DEPTH) {
        fprintf(stderr, "warning: not descending below '%s' (depth limit)\n",
                dirpath);
        return;
    }
    if (list_dir(dirpath, &names) != 0)
        return;
    for (i = 0; i < names.count; i++) {
        char *full = join_path(dirpath, names.names[i]);
        struct stat st;

        if (full == NULL)
            continue;
        if (lstat(full, &st) != 0) {
            free(full);
            continue;
        }
        if (S_ISREG(st.st_mode)) {
            classify_one(dirpath, names.names[i], &names, list);
        } else if (S_ISDIR(st.st_mode) && recursive) {
            scan_walk_dir(full, depth + 1, recursive, list);
        }
        free(full);
    }
    names_free(&names);
}

static int scan_file_arg(const char *path, CandidateList *list)
{
    char *copy = xstrdup(path);
    char *slash = strrchr(copy, '/');
    const char *dir;
    const char *base;
    NameList names;
    size_t i;
    struct stat st;
    int rc = -1;

    if (lstat(path, &st) != 0) {
        xerr_set(NULL, "cannot access '%s': %s", path, strerror(errno));
        free(copy);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        free(copy);
        return 0;
    }
    if (slash == NULL) {
        dir = ".";
        base = copy;
    } else if (slash == copy) {
        *slash = '\0';
        dir = "/";
        base = slash + 1;
    } else {
        *slash = '\0';
        dir = copy;
        base = slash + 1;
    }
    if (list_dir(dir, &names) != 0) {
        names.count = 0;
        names.cap = 0;
        names.names = NULL;
    }
    for (i = 0; i < names.count; i++) {
        if (strcmp(names.names[i], base) == 0) {
            classify_one(dir, base, &names, list);
            rc = 0;
            break;
        }
    }
    if (rc != 0) {
        /* The file may have disappeared between lstat and listing, or the
         * directory could not be read. Classify it on its own. */
        names_free(&names);
        names_add(&names, base);
        classify_one(dir, base, &names, list);
    }
    names_free(&names);
    free(copy);
    return 0;
}

int scan_paths(char *const *paths, size_t npaths, bool recursive,
               CandidateList *out, XErr *err)
{
    size_t i;

    memset(out, 0, sizeof(*out));
    for (i = 0; i < npaths; i++) {
        struct stat st;

        if (lstat(paths[i], &st) != 0) {
            xerr_set(err, "cannot access '%s': %s", paths[i],
                     strerror(errno));
            return -1;
        }
        if (S_ISDIR(st.st_mode)) {
            scan_walk_dir(paths[i], 0, recursive, out);
        } else if (S_ISREG(st.st_mode)) {
            if (scan_file_arg(paths[i], out) != 0) {
                xerr_set(err, "cannot scan '%s'", paths[i]);
                return -1;
            }
        } else {
            xerr_set(err, "'%s' is not a regular file or directory",
                     paths[i]);
            return -1;
        }
    }
    candidates_sort(out);
    return 0;
}

int scan_cwd(bool recursive, CandidateList *out, XErr *err)
{
    char cwd[] = ".";
    char *paths[1];

    paths[0] = cwd;
    return scan_paths(paths, 1, recursive, out, err);
}

static int cmp_candidates(const void *a, const void *b)
{
    const Candidate *ca = a;
    const Candidate *cb = b;
    return strcmp(ca->path, cb->path);
}

void candidates_sort(CandidateList *list)
{
    if (list->count > 1)
        qsort(list->items, list->count, sizeof(list->items[0]),
              cmp_candidates);
}

void candidates_free(CandidateList *list)
{
    size_t i;

    for (i = 0; i < list->count; i++) {
        free(list->items[i].path);
        free_parts(list->items[i].parts, list->items[i].nparts);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}