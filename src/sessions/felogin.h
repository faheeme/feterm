/*
 * FeLogin: an optional, clogin-style automatic login (off unless [sessions]
 * felogin = true). Credentials come from a file the user maintains,
 * .feloginrc beside config.ini, written in a subset of RANCID's .cloginrc
 * syntax:
 *
 *   add user       <glob> <username>
 *   add password   <glob> <login password> [<enable password>]
 *   add autoenable <glob> 0|1      (1: the login lands in enable mode already)
 *   add noenable   <glob> 0|1      (1: never go into enable mode)
 *
 * Values are bare words, {braced words} or "quoted words". For each directive
 * the first line whose glob matches the session's host wins. Other RANCID
 * directives are ignored, so an existing .cloginrc can be copied in.
 *
 * Safety rules:
 *  - The file must be a regular file owned by the user, mode 0600 or 0400
 *    (Windows: owned by the user, and no other account in its ACL), or it is
 *    refused. It is read again for every login and never cached.
 *  - A host key question is never answered: the login stops and hands over.
 *  - Each secret is typed at most once; a second prompt or an error stops the
 *    login, so a wrong password can't lock the account out.
 *  - Anything the user types, or 30 s without progress, stops it.
 *  - Every copy of a secret is wiped (explicit_bzero) when no longer needed.
 */
#ifndef TE_FELOGIN_H
#define TE_FELOGIN_H

#include <stdbool.h>
#include <stdint.h>
#include "common.h"
#include "sessions/session.h"

#define TE_FELOGIN_FILE        ".feloginrc"
#define TE_FELOGIN_FILE_MAX    (64 * 1024)
#define TE_FELOGIN_LINE_MAX    1024
#define TE_FELOGIN_SECRET_MAX  255
#define TE_FELOGIN_TIMEOUT_MS  30000u
#define TE_FELOGIN_TEXT_MAX    512    /* bytes of a screen line the state machine looks at */

typedef struct te_felogin_cred {
    char user[TE_SESS_USER_MAX + 1];
    char pass[TE_FELOGIN_SECRET_MAX + 1];
    char enable[TE_FELOGIN_SECRET_MAX + 1];
    bool autoenable;               /* the login already lands in enable mode */
    bool noenable;                 /* never send "enable" */
    bool matched;                  /* some line matched the host */
} te_felogin_cred;

/* Case-insensitive glob: '*', '?', and [abc] / [a-z] / [!x] classes. */
[[nodiscard]] bool felogin_glob(const char *pattern, const char *s);

/*
 * The credentials file: setting if it is set (absolute, or starting with ~/),
 * else .feloginrc in the directory of config_path (the config file in use),
 * else in the default config directory.
 */
[[nodiscard]] te_err felogin_path(const char *setting, const char *config_path, char *out, size_t outsz);

/*
 * Parse the file's text for host into out (wiped first). Lines with errors
 * are skipped with a warning naming the line, never its contents. Returns
 * TE_OK (out->matched tells whether anything applied) or TE_ERR_INVAL.
 */
[[nodiscard]] te_err felogin_parse(const char *text, size_t len, const char *host, te_felogin_cred *out);

/*
 * Open path with the safety checks, read it, and parse it for host. Errors:
 * TE_ERR_NOTFOUND (no file), TE_ERR_PERM (unsafe owner or permissions),
 * TE_ERR_INVAL / TE_ERR_IO / TE_ERR_NOMEM. why gets a short message for the
 * user (no secrets), e.g. "other users can read it: chmod 600 it".
 */
[[nodiscard]] te_err felogin_lookup(const char *path, const char *host, te_felogin_cred *out, char *why,
                                    size_t whysz);

void felogin_cred_wipe(te_felogin_cred *c);

/* ------------------------------------------------------------------------- */
/* The login itself: fed screen lines, it says what to type. */

typedef enum {
    TE_FL_NONE,           /* nothing to do yet */
    TE_FL_SEND_USER,      /* type felogin_answer() and Enter */
    TE_FL_SEND_PASS,
    TE_FL_SEND_ENABLE,    /* the "enable" command */
    TE_FL_SEND_ENABLE_PASS,
    TE_FL_DONE,           /* logged in (and in enable mode if asked) */
    TE_FL_ABORT,          /* stopped: felogin_reason() says why */
} te_fl_action;

typedef enum { TE_FL_ST_LOGIN, TE_FL_ST_ENABLE, TE_FL_ST_FINISHED } te_fl_state;

typedef struct te_felogin {
    te_felogin_cred cred;
    te_fl_state     state;
    bool            allow_enable;  /* false for devices without Cisco-style enable (Juniper) */
    bool            sent_user, sent_pass, sent_enable, sent_enable_pass;
    bool            armed;         /* only lines after armed_abs count (the last answer's line) */
    uint64_t        armed_abs;
    uint64_t        next_abs;      /* first screen line not yet read (see felogin_pump) */
    uint64_t        deadline_ms;
    const char     *reason;        /* static text, set on TE_FL_ABORT */
} te_felogin;

/* Start a login with c (copied; the caller wipes its own copy). start_abs is the
 * absolute number of the line the connection's output begins on: older lines
 * (a reconnected pane's history) are never read. */
void felogin_start(te_felogin *f, const te_felogin_cred *c, bool allow_enable, uint64_t start_abs,
                   uint64_t now_ms);

/*
 * Feed one screen line. abs is its absolute line number (it grows as the
 * screen scrolls); cursor is true for the line the cursor is on, the only
 * one a prompt is looked for in (it may be fed again as more arrives).
 * Completed lines are checked for errors and host-key questions.
 */
te_fl_action felogin_line(te_felogin *f, uint64_t abs, const char *text, bool cursor, uint64_t now_ms);

/* TE_FL_ABORT once the login has made no progress for TE_FELOGIN_TIMEOUT_MS. */
te_fl_action felogin_tick(te_felogin *f, uint64_t now_ms);

/* The text a TE_FL_SEND_* action types (without the Enter). */
const char *felogin_answer(const te_felogin *f, te_fl_action a);
const char *felogin_reason(const te_felogin *f);

/* Wipe and free a heap login (*f set to nullptr). */
void felogin_free(te_felogin **f);

#endif
