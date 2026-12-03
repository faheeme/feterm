#include "update/update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config/ini.h"
#include "config/paths.h"
#include "util/str.h"

bool update_parse_version(const char *s, te_version *out)
{
    if (s == nullptr) {
        return false;
    }
    if (*s == 'v') {
        s++;
    }
    uint32_t part[3] = { 0 };
    for (int i = 0; i < 3; i++) {
        if (*s < '0' || *s > '9') {
            return false;
        }
        uint32_t v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (uint32_t)(*s - '0');
            if (++digits > 5 || v > 65535u) {
                return false;
            }
            s++;
        }
        part[i] = v;
        if (i < 2) {
            if (*s != '.') {
                return false;
            }
            s++;
        }
    }
    if (*s != '\0') {
        return false;
    }
    out->major = part[0];
    out->minor = part[1];
    out->patch = part[2];
    return true;
}

int update_version_cmp(const te_version *a, const te_version *b)
{
    if (a->major != b->major) return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor) return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch) return a->patch < b->patch ? -1 : 1;
    return 0;
}

void update_version_str(const te_version *v, char *out, size_t outsz)
{
    (void)str_fmt(out, outsz, "%u.%u.%u", (unsigned)v->major, (unsigned)v->minor, (unsigned)v->patch);
}

/* ------------------------------------------------------------------------- */
/* A tiny JSON scanner: only what is needed to find one top-level string. */

typedef struct jscan {
    const char *s;
    size_t      len, i;
} jscan;

static void skip_ws(jscan *j)
{
    while (j->i < j->len && (j->s[j->i] == ' ' || j->s[j->i] == '\t' || j->s[j->i] == '\n' || j->s[j->i] == '\r')) {
        j->i++;
    }
}

/* At a '"': read the string into out (escapes other than \" \\ \/ make it "not ours"). */
static bool read_string(jscan *j, char *out, size_t outsz, bool *plain)
{
    if (j->i >= j->len || j->s[j->i] != '"') {
        return false;
    }
    j->i++;
    size_t k = 0;
    *plain = true;
    while (j->i < j->len) {
        char c = j->s[j->i++];
        if (c == '"') {
            if (outsz > 0) out[k < outsz ? k : outsz - 1] = '\0';
            return true;
        }
        if ((unsigned char)c < 0x20) {
            return false;   /* raw control characters are invalid JSON */
        }
        if (c == '\\') {
            if (j->i >= j->len) {
                return false;
            }
            char e = j->s[j->i++];
            if (e == 'u') {
                if (j->i + 4 > j->len) return false;
                j->i += 4;
                *plain = false;
                continue;
            }
            if (e != '"' && e != '\\' && e != '/') {
                *plain = false;
                continue;
            }
            c = e;
        }
        if (k + 1 < outsz) {
            out[k] = c;
        } else {
            *plain = false;   /* too long to be what we look for */
        }
        k++;
    }
    return false;
}

bool update_tag_from_json(const char *json, size_t len, te_version *out)
{
    if (json == nullptr || len == 0 || len > TE_UPD_API_MAX) {
        return false;
    }
    jscan j = { .s = json, .len = len, .i = 0 };
    skip_ws(&j);
    if (j.i >= j.len || j.s[j.i] != '{') {
        return false;
    }
    int depth = 0;
    bool expect_key = false;
    while (j.i < j.len) {
        char c = j.s[j.i];
        if (c == '"') {
            char buf[64] = { 0 };
            bool plain = false;
            bool is_key = depth == 1 && expect_key;
            if (!read_string(&j, buf, sizeof buf, &plain)) {
                return false;
            }
            if (is_key) {
                expect_key = false;
                skip_ws(&j);
                if (j.i >= j.len || j.s[j.i] != ':') {
                    return false;
                }
                j.i++;
                skip_ws(&j);
                if (plain && strcmp(buf, "tag_name") == 0) {
                    char val[TE_UPD_VERSION_MAX + 2] = { 0 };
                    bool vplain = false;
                    if (!read_string(&j, val, sizeof val, &vplain)) {
                        return false;
                    }
                    return vplain && update_parse_version(val, out);
                }
            }
            continue;
        }
        if (c == '{' || c == '[') {
            if (++depth > 64) {
                return false;
            }
            expect_key = c == '{' && depth == 1;
        } else if (c == '}' || c == ']') {
            if (--depth <= 0) {
                return false;   /* end of the top-level object: no tag */
            }
        } else if (c == ',' && depth == 1) {
            expect_key = true;
        }
        j.i++;
    }
    return false;
}

/* ------------------------------------------------------------------------- */

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool update_sum_for(const char *sums, size_t len, const char *file, uint8_t out[32])
{
    size_t flen = strlen(file);
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && sums[i] != '\n') i++;
        size_t end = i;
        i++;   /* past the newline */
        if (end > start && sums[end - 1] == '\r') end--;
        /* "<64 hex><space><space or *><name>" */
        if (end - start != 64 + 2 + flen || sums[start + 64] != ' ' ||
            (sums[start + 65] != ' ' && sums[start + 65] != '*') ||
            memcmp(sums + start + 66, file, flen) != 0) {
            continue;
        }
        uint8_t h[32] = { 0 };
        bool ok = true;
        for (size_t b = 0; b < 32 && ok; b++) {
            int hi = hexval(sums[start + 2 * b]);
            int lo = hexval(sums[start + 2 * b + 1]);
            ok = hi >= 0 && lo >= 0;
            if (ok) {
                h[b] = (uint8_t)(((unsigned)hi << 4) | (unsigned)lo);
            }
        }
        if (ok) {
            memcpy(out, h, 32);
            return true;
        }
    }
    return false;
}

te_err update_setup_name(const te_version *v, char *out, size_t outsz)
{
    return str_fmt(out, outsz, "feterm-%u.%u.%u-windows-x64-setup.exe", (unsigned)v->major, (unsigned)v->minor,
                   (unsigned)v->patch);
}

te_err update_download_path(const te_version *v, const char *file, char *out, size_t outsz)
{
    return str_fmt(out, outsz, "/" TE_UPD_PROJECT "/-/releases/v%u.%u.%u/downloads/%s", (unsigned)v->major,
                   (unsigned)v->minor, (unsigned)v->patch, file);
}

te_err update_page_url(const te_version *v, char *out, size_t outsz)
{
    return str_fmt(out, outsz, TE_UPD_PAGE_URL "/v%u.%u.%u", (unsigned)v->major, (unsigned)v->minor,
                   (unsigned)v->patch);
}

/* ------------------------------------------------------------------------- */
/* State */

static te_err state_kv(void *user, const char *section, const char *key, const char *value, const char *path,
                       unsigned line)
{
    (void)path;
    (void)line;
    te_update_state *st = user;
    if (strcmp(section, "update") != 0) {
        return TE_OK;
    }
    long long v = 0;
    if (strcmp(key, "last_check") == 0) {
        char *end = nullptr;
        v = strtoll(value, &end, 10);
        if (end != nullptr && *end == '\0' && v >= 0) {
            st->last_check = (int64_t)v;
        }
    } else if (strcmp(key, "skip") == 0) {
        te_version ver = { 0 };
        if (update_parse_version(value, &ver)) {
            update_version_str(&ver, st->skip, sizeof st->skip);
        }
    }
    return TE_OK;
}

void update_state_load(const char *path, te_update_state *st)
{
    memset(st, 0, sizeof *st);
    if (path == nullptr || ini_parse_file(path, state_kv, st) != TE_OK) {
        memset(st, 0, sizeof *st);
    }
}

te_err update_state_save(const char *path, const te_update_state *st)
{
    char tmp[TE_PATH_MAX] = { 0 };
    char text[160] = { 0 };
    te_err rc = str_fmt(tmp, sizeof tmp, "%s.tmp", path);
    if (rc == TE_OK) {
        rc = str_fmt(text, sizeof text, "; FeTerm update check (written by FeTerm)\n[update]\nlast_check = %lld\nskip = %s\n",
                     (long long)st->last_check, st->skip);
    }
    if (rc != TE_OK) {
        return rc;
    }
    FILE *f = fopen(tmp, "wb");
    if (f == nullptr) {
        return TE_ERR_IO;
    }
    size_t n = strlen(text);
    bool ok = fwrite(text, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    if (ok) {
        (void)remove(path);   /* Windows rename does not replace */
        ok = rename(tmp, path) == 0;
    }
    if (!ok) {
        (void)remove(tmp);
        return TE_ERR_IO;
    }
    return TE_OK;
}

bool update_due(const te_update_state *st, int64_t now)
{
    return st->last_check <= 0 || now < st->last_check || now - st->last_check >= TE_UPD_INTERVAL_S;
}
