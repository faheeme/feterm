/*
 * A saved command snippet: one INI file per snippet under
 * <config dir>/snippets/<folder...>/<name>.ini, stored by te_store.
 *
 *   [snippet]
 *   description = Show BGP for a prefix
 *   command = show ip bgp {prefix}      ; repeat "command" for each line
 *   command = show ip route {prefix}
 *   enter = true                        ; press Enter after the last line
 *
 * {name} is a placeholder filled in from a small form before sending;
 * {{ and }} are literal braces. Values typed for placeholders never carry
 * control characters, so a value cannot add a line or an escape sequence.
 */
#ifndef TE_SNIPPET_H
#define TE_SNIPPET_H

#include <stdbool.h>
#include "common.h"
#include "sessions/session.h"

#define TE_SNIP_DESC_MAX   200     /* bytes */
#define TE_SNIP_CMD_MAX    4095    /* bytes of the whole command, lines joined by '\n' */
#define TE_SNIP_LINES_MAX  64
#define TE_SNIP_VARS_MAX   16
#define TE_SNIP_VAR_MAX    32      /* placeholder name: [A-Za-z0-9_-] */
#define TE_SNIP_VALUE_MAX  256     /* one placeholder value */
#define TE_SNIP_FILE_MAX   (TE_SNIP_CMD_MAX + TE_SNIP_LINES_MAX * 16 + TE_SNIP_DESC_MAX + 128)

typedef struct te_snippet {
    char name[TE_SESS_NAME_MAX + 1];
    char folder[TE_SESS_FOLDER_MAX + 1];
    char description[TE_SNIP_DESC_MAX + 1];
    char command[TE_SNIP_CMD_MAX + 1];
    bool enter;
} te_snippet;

void snippet_defaults(te_snippet *s);

/* A name that is a valid session name and also safe on Windows (no :*?"<>|, no CON, NUL, COM1...). */
bool snippet_name_valid(const char *name);
/* Command: at most TE_SNIP_LINES_MAX lines and TE_SNIP_CMD_MAX bytes, valid UTF-8, no control
 * characters other than '\n' and '\t', not empty. */
bool snippet_command_valid(const char *cmd);
bool snippet_validate(const te_snippet *s, const char **why);

/* INI key handler for one snippet file; "command" keys append a line. */
[[nodiscard]] te_err snippet_parse_kv(te_snippet *s, const char *section, const char *key, const char *value);
[[nodiscard]] te_err snippet_serialize(const te_snippet *s, char *out, size_t outsz);

/* Placeholder names in order of first use, without duplicates. Returns how many (at most max). */
size_t snippet_vars(const char *cmd, char (*names)[TE_SNIP_VAR_MAX + 1], size_t max);
/*
 * Replace every {name} with values[i] for names[i]; {{ and }} become { and }.
 * Control characters in values are dropped. A placeholder with no value given
 * stays as it is. Fails with TE_ERR_TRUNC if the result does not fit.
 */
[[nodiscard]] te_err snippet_expand(const char *cmd, const char (*names)[TE_SNIP_VAR_MAX + 1],
                                    const char *const *values, size_t n, char *out, size_t outsz);

/* First line of the command, cut at outsz (for previews). */
void snippet_first_line(const char *cmd, char *out, size_t outsz);

#endif
