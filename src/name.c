#include "name.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* Return the length of a valid UTF-8 sequence, or 0 if invalid. */
static size_t utf8_seq(const unsigned char *p, size_t avail)
{
    unsigned char b;
    size_t need;
    size_t i;
    unsigned int cp;

    if (avail == 0)
        return 0;
    b = p[0];
    if (b < 0x80)
        return 1;
    if (b >= 0xC2 && b <= 0xDF) {
        need = 1;
        cp = b & 0x1F;
    } else if (b >= 0xE0 && b <= 0xEF) {
        need = 2;
        cp = b & 0x0F;
    } else if (b >= 0xF0 && b <= 0xF4) {
        need = 3;
        cp = b & 0x07;
    } else {
        return 0;
    }
    if (avail < need + 1)
        return 0;
    for (i = 1; i <= need; i++) {
        if ((p[i] & 0xC0) != 0x80)
            return 0;
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    if (need == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)))
        return 0;
    if (need == 3 && (cp < 0x10000 || cp > 0x10FFFF))
        return 0;
    return need + 1;
}

static bool forbidden_char(unsigned char c)
{
    if (c < 0x20 || c == 0x7F)
        return true;
    switch (c) {
    case '/':
    case '\\':
    case '<':
    case '>':
    case ':':
    case '"':
    case '|':
    case '?':
    case '*':
        return true;
    default:
        return false;
    }
}

static bool reserved_windows_name(const char *name)
{
    static const char *reserved[] = {
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
    };
    const char *dot;
    size_t base_len;
    size_t i;
    char base[16];

    dot = strchr(name, '.');
    base_len = dot == NULL ? strlen(name) : (size_t)(dot - name);
    if (base_len == 0 || base_len >= sizeof(base))
        return false;
    for (i = 0; i < base_len; i++)
        base[i] = (char)tolower((unsigned char)name[i]);
    base[base_len] = '\0';
    for (i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        if (strcmp(base, reserved[i]) == 0)
            return true;
    }
    return false;
}

static void trim_edges(char *s)
{
    size_t len;
    size_t start = 0;

    len = strlen(s);
    while (start < len && (s[start] == ' ' || s[start] == '\t' ||
                           s[start] == '\r' || s[start] == '\n' ||
                           s[start] == '.'))
        start++;
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
        len -= start;
    }
    while (len > 0) {
        char c = s[len - 1];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '.')
            break;
        s[--len] = '\0';
    }
}

int name_sanitize(const char *in, char *out, size_t cap, XErr *err)
{
    size_t max_out;
    size_t oi = 0;
    size_t i = 0;
    size_t len;

    if (out == NULL || cap < 2) {
        xerr_set(err, "internal error: output name buffer too small");
        return -1;
    }
    max_out = cap - 1;
    if (max_out > XU_MAX_NAME)
        max_out = XU_MAX_NAME;
    if (in != NULL) {
        len = strlen(in);
        while (i < len) {
            unsigned char c = (unsigned char)in[i];
            size_t seq = utf8_seq((const unsigned char *)in + i, len - i);
            if (seq == 0 || forbidden_char(c)) {
                if (oi + 1 > max_out)
                    break;
                out[oi++] = '_';
                i++;
                continue;
            }
            if (oi + seq > max_out)
                break;
            memcpy(out + oi, in + i, seq);
            oi += seq;
            i += seq;
        }
    }
    out[oi] = '\0';
    trim_edges(out);
    if (out[0] == '\0' || strcmp(out, ".") == 0 || strcmp(out, "..") == 0) {
        (void)snprintf(out, cap, "Xbox Game");
    } else if (reserved_windows_name(out)) {
        if (strlen(out) + 1 < cap) {
            memmove(out + 1, out, strlen(out) + 1);
            out[0] = '_';
        }
    }
    return 0;
}

bool name_component_valid(const char *comp, size_t len, XErr *err)
{
    size_t i;

    if (comp == NULL || len == 0) {
        xerr_set(err, "archive contains an empty path component");
        return false;
    }
    if (len > XU_MAX_COMPONENT) {
        xerr_set(err, "archive path component is longer than %u bytes",
                 (unsigned)XU_MAX_COMPONENT);
        return false;
    }
    if ((len == 1 && comp[0] == '.') ||
        (len == 2 && comp[0] == '.' && comp[1] == '.')) {
        xerr_set(err, "archive contains a '.' or '..' path component");
        return false;
    }
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)comp[i];
        if (c == '/' || c == '\\' || c == '\0' || c < 0x20 || c == 0x7F) {
            xerr_set(err, "archive contains an unsafe path component");
            return false;
        }
    }
    return true;
}

/* Strip one suffix case-insensitively, modifying the buffer. */
static bool strip_suffix(char *s, const char *suffix)
{
    size_t slen;
    size_t xlen;

    slen = strlen(s);
    xlen = strlen(suffix);
    if (xlen > slen)
        return false;
    if (!str_ieq(s + slen - xlen, suffix))
        return false;
    s[slen - xlen] = '\0';
    return true;
}

static bool suffix_is_digits(const char *s, size_t len)
{
    size_t i;

    if (len == 0)
        return false;
    for (i = 0; i < len; i++) {
        if (!isdigit((unsigned char)s[i]))
            return false;
    }
    return true;
}

/* Strip multipart/archive suffixes such as .part01.rar, .r00, .7z.001. */
static void strip_archive_suffixes(char *s)
{
    int rounds;

    for (rounds = 0; rounds < 8; rounds++) {
        size_t len = strlen(s);
        char *dot;

        if (len == 0)
            return;

        if (str_iendswith(s, ".rar")) {
            dot = NULL;
            /* Look for .partNN before .rar. */
            {
                size_t i;
                for (i = 0; i + 5 <= len; i++) {
                    if (s[i] == '.' &&
                        tolower((unsigned char)s[i + 1]) == 'p' &&
                        tolower((unsigned char)s[i + 2]) == 'a' &&
                        tolower((unsigned char)s[i + 3]) == 'r' &&
                        tolower((unsigned char)s[i + 4]) == 't') {
                        const char *digits = s + i + 5;
                        const char *end = digits;

                        while (isdigit((unsigned char)*end))
                            end++;
                        if (end != digits && str_iendswith(end, ".rar") &&
                            end[4] == '\0') {
                            dot = s + i;
                            break;
                        }
                    }
                }
            }
            if (dot != NULL) {
                *dot = '\0';
                continue;
            }
            if (strip_suffix(s, ".rar"))
                continue;
        }
        if ((str_iendswith(s, ".7z") || str_iendswith(s, ".zip"))) {
            dot = strrchr(s, '.');
            if (dot != NULL && suffix_is_digits(dot + 1, strlen(dot + 1))) {
                *dot = '\0';
                continue;
            }
            if (strip_suffix(s, ".7z") || strip_suffix(s, ".zip"))
                continue;
        }
        if (len >= 4) {
            char *tail = s + len - 4;
            if (tail[0] == '.' &&
                (tail[1] == 'r' || tail[1] == 'R' ||
                 tail[1] == 's' || tail[1] == 'S' ||
                 tail[1] == 'z' || tail[1] == 'Z') &&
                isdigit((unsigned char)tail[2]) &&
                isdigit((unsigned char)tail[3])) {
                *tail = '\0';
                continue;
            }
        }
        if (str_iendswith(s, ".001")) {
            char *cut = s + strlen(s) - 4;
            if (cut > s && str_iendswith(s, ".7z.001"))
                cut = s + strlen(s) - 7;
            else if (cut > s && str_iendswith(s, ".zip.001"))
                cut = s + strlen(s) - 8;
            else
                cut = NULL;
            if (cut != NULL) {
                *cut = '\0';
                continue;
            }
        }
        if (strip_suffix(s, ".xiso") || strip_suffix(s, ".iso"))
            continue;
        break;
    }
}

static int sanitize_basename(const char *path, const char *internal_suffix,
                             char *out, size_t cap, XErr *err)
{
    char buf[XU_MAX_PATH];
    const char *base;
    size_t len;

    base = path_basename(path);
    len = strlen(base);
    if (len == 0) {
        xerr_set(err, "cannot derive a name from '%s'", path);
        return -1;
    }
    if (len >= sizeof(buf)) {
        xerr_set(err, "file name is too long: %s", path);
        return -1;
    }
    memcpy(buf, base, len + 1);

    if (internal_suffix != NULL) {
        if (str_iendswith(buf, internal_suffix)) {
            buf[strlen(buf) - strlen(internal_suffix)] = '\0';
        } else if (str_iendswith(buf, ".xiso")) {
            buf[strlen(buf) - 5] = '\0';
        } else if (str_iendswith(buf, ".iso")) {
            buf[strlen(buf) - 4] = '\0';
        }
    } else {
        strip_archive_suffixes(buf);
    }

    return name_sanitize(buf, out, cap, err);
}

int name_from_iso(const char *path, char *out, size_t cap, XErr *err)
{
    return sanitize_basename(path, ".iso", out, cap, err);
}

int name_from_archive(const char *path, char *out, size_t cap, XErr *err)
{
    return sanitize_basename(path, NULL, out, cap, err);
}

int name_from_member(const char *member, char *out, size_t cap, XErr *err)
{
    return sanitize_basename(member, ".iso", out, cap, err);
}