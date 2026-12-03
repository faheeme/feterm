#include "sessions/snippet.h"

#include <string.h>
#include <strings.h>

#include "util/str.h"
#include "util/utf8.h"

void snippet_defaults(te_snippet *s)
{
    memset(s, 0, sizeof *s);
    s->enter = true;
}

/* Valid UTF-8; control characters allowed only when listed in allow. */
static bool clean_utf8(const char *s, const char *allow)
{
    te_utf8_dec d = { 0 };
    te_utf8_res last = TE_UTF8_DONE;
    for (; *s != '\0'; s++) {
        uint32_t cp = 0;
        last = utf8_feed(&d, (uint8_t)*s, &cp);
        if (last == TE_UTF8_ERROR || last == TE_UTF8_ERROR_REPROCESS) {
            return false;
        }
        if (last == TE_UTF8_DONE && (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) &&
            (cp >= 0x80 || cp == 0 || strchr(allow, (int)cp) == nullptr)) {
            return false;
        }
    }
    return last == TE_UTF8_DONE;
}

bool snippet_name_valid(const char *name)
{
    if (!session_name_valid(name) || strpbrk(name, ":*?\"<>|") != nullptr) {
        return false;
    }
    size_t n = strlen(name);
    if (name[n - 1] == '.') {
        return false;   /* Windows drops a trailing dot */
    }
    /* Reserved device names, with or without an extension. */
    static const char *const dev[] = { "CON", "PRN", "AUX", "NUL" };
    size_t stem = strcspn(name, ".");
    for (size_t i = 0; i < TE_ARRAY_LEN(dev); i++) {
        if (stem == 3 && strncasecmp(name, dev[i], 3) == 0) {
            return false;
        }
    }
    if (stem == 4 && (strncasecmp(name, "COM", 3) == 0 || strncasecmp(name, "LPT", 3) == 0) && name[3] >= '0' &&
        name[3] <= '9') {
        return false;
    }
    return true;
}

bool snippet_command_valid(const char *cmd)
{
    if (cmd == nullptr) {
        return false;
    }
    size_t n = strnlen(cmd, TE_SNIP_CMD_MAX + 1);
    if (n == 0 || n > TE_SNIP_CMD_MAX || !clean_utf8(cmd, "\n\t")) {
        return false;
    }
    size_t lines = 1;
    bool any = false;
    for (const char *p = cmd; *p != '\0'; p++) {
        lines += *p == '\n';
        any = any || (*p != '\n' && *p != ' ' && *p != '\t');
    }
    return lines <= TE_SNIP_LINES_MAX && any;
}

bool snippet_validate(const te_snippet *s, const char **why)
{
    const char *w = nullptr;
    if (!snippet_name_valid(s->name)) {
        w = "Name: 1-64 characters, none of / \\ : * ? \" < > |, not starting with '.' or '-'";
    } else if (!session_folder_valid(s->folder)) {
        w = "Invalid folder";
    } else if (strnlen(s->description, TE_SNIP_DESC_MAX + 1) > TE_SNIP_DESC_MAX || !clean_utf8(s->description, "")) {
        w = "Description: at most 200 characters, no control characters";
    } else if (!snippet_command_valid(s->command)) {
        w = "Command: 1-64 lines, at most 4095 bytes";
    }
    if (why != nullptr) {
        *why = w;
    }
    return w == nullptr;
}

te_err snippet_parse_kv(te_snippet *s, const char *section, const char *key, const char *value)
{
    if (strcmp(section, "snippet") != 0) {
        return TE_OK;   /* unknown sections are ignored: written by a newer version */
    }
    if (strcmp(key, "description") == 0) {
        if (!clean_utf8(value, "") || str_copy(s->description, sizeof s->description, value) != TE_OK) {
            return TE_ERR_PARSE;
        }
        return TE_OK;
    }
    if (strcmp(key, "command") == 0) {
        if (!clean_utf8(value, "\t")) {
            return TE_ERR_PARSE;
        }
        size_t lines = 1;
        for (const char *p = s->command; *p != '\0'; p++) lines += *p == '\n';
        if (s->command[0] != '\0' && lines >= TE_SNIP_LINES_MAX) {
            return TE_ERR_RANGE;
        }
        char copy[TE_SNIP_CMD_MAX + 1] = { 0 };
        (void)str_copy(copy, sizeof copy, s->command);
        te_err rc = TE_OK;
        if (s->command[0] != '\0') {
            rc = str_append(copy, sizeof copy, "\n");   /* empty lines before the first text are dropped */
        }
        if (rc == TE_OK) rc = str_append(copy, sizeof copy, value);
        if (rc != TE_OK) {
            return TE_ERR_RANGE;
        }
        (void)str_copy(s->command, sizeof s->command, copy);
        return TE_OK;
    }
    if (strcmp(key, "enter") == 0) {
        return str_to_bool(value, &s->enter) ? TE_OK : TE_ERR_PARSE;
    }
    return TE_OK;
}

te_err snippet_serialize(const te_snippet *s, char *out, size_t outsz)
{
    if (outsz == 0) {
        return TE_ERR_INVAL;
    }
    out[0] = '\0';
    if (!snippet_command_valid(s->command)) {
        return TE_ERR_INVAL;
    }
    te_err rc = str_append(out, outsz, "[snippet]\n");
    if (rc == TE_OK && s->description[0] != '\0') {
        rc = str_append(out, outsz, "description = ");
        if (rc == TE_OK) rc = str_append(out, outsz, s->description);
        if (rc == TE_OK) rc = str_append(out, outsz, "\n");
    }
    const char *p = s->command;
    while (rc == TE_OK) {
        size_t len = strcspn(p, "\n");
        char line[TE_SNIP_CMD_MAX + 1] = { 0 };
        rc = str_copy_n(line, sizeof line, p, len);
        if (rc == TE_OK) rc = str_append(out, outsz, "command = ");
        if (rc == TE_OK) rc = str_append(out, outsz, str_trim(line));
        if (rc == TE_OK) rc = str_append(out, outsz, "\n");
        if (p[len] == '\0') {
            break;
        }
        p += len + 1;
    }
    if (rc == TE_OK) rc = str_append(out, outsz, s->enter ? "enter = true\n" : "enter = false\n");
    return rc;
}

static bool var_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/* Length of the placeholder name starting at p (just after '{'), or 0 if p is not one. */
static size_t var_len(const char *p)
{
    size_t n = 0;
    while (n <= TE_SNIP_VAR_MAX && var_char(p[n])) {
        n++;
    }
    return n > 0 && n <= TE_SNIP_VAR_MAX && p[n] == '}' ? n : 0;
}

size_t snippet_vars(const char *cmd, char (*names)[TE_SNIP_VAR_MAX + 1], size_t max)
{
    size_t count = 0;
    for (const char *p = cmd; *p != '\0'; p++) {
        if (p[0] == '{' && p[1] == '{') {
            p++;
            continue;
        }
        if (p[0] != '{') {
            continue;
        }
        size_t n = var_len(p + 1);
        if (n == 0) {
            continue;
        }
        bool seen = false;
        for (size_t i = 0; i < count; i++) {
            if (strlen(names[i]) == n && strncmp(names[i], p + 1, n) == 0) {
                seen = true;
                break;
            }
        }
        if (!seen && count < max) {
            memcpy(names[count], p + 1, n);
            names[count][n] = '\0';
            count++;
        }
        p += n + 1;
    }
    return count;
}

static te_err put_bytes(char *out, size_t outsz, size_t *k, const char *s, size_t n)
{
    if (n >= outsz - *k) {
        return TE_ERR_TRUNC;
    }
    memcpy(out + *k, s, n);
    *k += n;
    out[*k] = '\0';
    return TE_OK;
}

/* Append value without control characters (and without broken UTF-8). */
static te_err put_value(char *out, size_t outsz, size_t *k, const char *v)
{
    te_utf8_dec d = { 0 };
    size_t start = 0;
    for (size_t i = 0; v[i] != '\0'; i++) {
        uint32_t cp = 0;
        te_utf8_res r = utf8_feed(&d, (uint8_t)v[i], &cp);
        if (r == TE_UTF8_MORE) {
            continue;
        }
        if (r == TE_UTF8_DONE && cp >= 0x20 && cp != 0x7F && !(cp >= 0x80 && cp <= 0x9F)) {
            te_err rc = put_bytes(out, outsz, k, v + start, i + 1 - start);
            if (rc != TE_OK) {
                return rc;
            }
        } else if (r == TE_UTF8_ERROR_REPROCESS && i > start) {
            d = (te_utf8_dec){ 0 };
            start = i;
            i--;   /* feed this byte again as the start of a new sequence */
            continue;
        }
        start = i + 1;
    }
    return TE_OK;
}

te_err snippet_expand(const char *cmd, const char (*names)[TE_SNIP_VAR_MAX + 1], const char *const *values,
                      size_t n, char *out, size_t outsz)
{
    if (outsz == 0) {
        return TE_ERR_INVAL;
    }
    out[0] = '\0';
    size_t k = 0;
    te_err rc = TE_OK;
    for (const char *p = cmd; *p != '\0' && rc == TE_OK; p++) {
        if ((p[0] == '{' && p[1] == '{') || (p[0] == '}' && p[1] == '}')) {
            rc = put_bytes(out, outsz, &k, p, 1);
            p++;
            continue;
        }
        size_t vl = p[0] == '{' ? var_len(p + 1) : 0;
        if (vl > 0) {
            size_t i = 0;
            while (i < n && !(strlen(names[i]) == vl && strncmp(names[i], p + 1, vl) == 0)) {
                i++;
            }
            if (i < n && values[i] != nullptr) {
                rc = put_value(out, outsz, &k, values[i]);
                p += vl + 1;
                continue;
            }
        }
        rc = put_bytes(out, outsz, &k, p, 1);
    }
    if (rc != TE_OK) {
        out[0] = '\0';
    }
    return rc;
}

void snippet_first_line(const char *cmd, char *out, size_t outsz)
{
    if (outsz == 0) {
        return;
    }
    size_t len = strcspn(cmd, "\n");
    if (len >= outsz) {
        len = outsz - 1;
        /* Do not cut a UTF-8 sequence in half. */
        while (len > 0 && ((unsigned char)cmd[len] & 0xC0u) == 0x80u) {
            len--;
        }
    }
    memcpy(out, cmd, len);
    out[len] = '\0';
}
