#include "sessions/felogin.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "config/paths.h"
#include "sessions/launch.h"
#include "util/log.h"
#include "util/mem.h"
#include "util/os.h"
#include "util/str.h"

#define WORDS_MAX 6

/* ------------------------------------------------------------------------- */
/* Glob */

static unsigned char lower_c(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + ('a' - 'A')) : c;
}

/* A [...] class starting just after the '['. On success *pp is past the ']'
 * and *ok is true; a class with no ']' leaves *ok false. */
static bool class_match(const char **pp, unsigned char c, bool *ok)
{
    const char *p = *pp;
    bool neg = false;
    bool hit = false;
    *ok = false;
    if (*p == '!' || *p == '^') {
        neg = true;
        p++;
    }
    bool first = true;
    while (*p != '\0' && (*p != ']' || first)) {
        unsigned char lo = lower_c((unsigned char)*p);
        unsigned char hi = lo;
        if (p[1] == '-' && p[2] != '\0' && p[2] != ']') {
            hi = lower_c((unsigned char)p[2]);
            p += 3;
        } else {
            p++;
        }
        unsigned char lc = lower_c(c);
        if (lc >= lo && lc <= hi) {
            hit = true;
        }
        first = false;
    }
    if (*p != ']') {
        return false;
    }
    *pp = p + 1;
    *ok = true;
    return hit != neg;
}

bool felogin_glob(const char *pattern, const char *s)
{
    if (pattern == nullptr || s == nullptr) {
        return false;
    }
    const char *p = pattern;
    const char *star_p = nullptr;
    const char *star_s = nullptr;
    while (*s != '\0') {
        if (*p == '*') {
            while (*p == '*') {
                p++;
            }
            if (*p == '\0') {
                return true;
            }
            star_p = p;
            star_s = s;
            continue;
        }
        bool m = false;
        const char *np = p;
        if (*p == '?') {
            m = true;
            np = p + 1;
        } else if (*p == '[') {
            const char *q = p + 1;
            bool ok = false;
            m = class_match(&q, (unsigned char)*s, &ok);
            if (ok) {
                np = q;
            } else {
                m = *s == '[';   /* no closing ']': a literal '[' */
                np = p + 1;
            }
        } else if (*p != '\0') {
            m = lower_c((unsigned char)*p) == lower_c((unsigned char)*s);
            np = p + 1;
        }
        if (m) {
            p = np;
            s++;
        } else if (star_p != nullptr) {
            p = star_p;
            s = ++star_s;
        } else {
            return false;
        }
    }
    while (*p == '*') {
        p++;
    }
    return *p == '\0';
}

/* ------------------------------------------------------------------------- */
/* The file */

te_err felogin_path(const char *setting, const char *config_path, char *out, size_t outsz)
{
    if (out == nullptr || outsz == 0) {
        return TE_ERR_INVAL;
    }
    out[0] = '\0';
    if (setting != nullptr && setting[0] != '\0') {
        te_err rc = launch_expand_home(setting, out, outsz);
        if (rc != TE_OK) {
            return rc;
        }
        if (!os_path_is_absolute(out)) {
            out[0] = '\0';
            return TE_ERR_INVAL;
        }
        return TE_OK;
    }
    char dir[TE_PATH_MAX] = { 0 };
    if (config_path != nullptr && config_path[0] != '\0') {
        te_err rc = str_copy(dir, sizeof dir, config_path);
        if (rc != TE_OK) {
            return rc;
        }
        char *slash = strrchr(dir, '/');
#ifdef _WIN32
        char *bs = strrchr(dir, '\\');
        if (bs != nullptr && (slash == nullptr || bs > slash)) {
            slash = bs;
        }
#endif
        if (slash == nullptr) {
            (void)str_copy(dir, sizeof dir, ".");
        } else if (slash == dir) {
            dir[1] = '\0';   /* "/config.ini": the root */
        } else {
            *slash = '\0';
        }
    } else {
        te_err rc = paths_config_dir(dir, sizeof dir);
        if (rc != TE_OK) {
            return rc;
        }
    }
    size_t dl = strlen(dir);
    bool sep = dl > 0 && (dir[dl - 1] == '/' || dir[dl - 1] == '\\');
    return str_fmt(out, outsz, "%s%s%s", dir, sep ? "" : "/", TE_FELOGIN_FILE);
}

static bool is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/*
 * The next word of a line, Tcl-style: {braced} (taken as is, nested braces
 * allowed), "quoted" (backslash escapes), or bare (backslash escapes).
 * Returns 1 for a word, 0 at the end of the line, -1 for an error. Control
 * characters are refused anywhere in a word: a value is typed into a device,
 * and a stray CR or LF there would run a command.
 */
static int next_word(const char **pp, char *out, size_t outsz)
{
    const char *p = *pp;
    while (is_blank(*p)) {
        p++;
    }
    if (*p == '\0') {
        *pp = p;
        return 0;
    }
    size_t n = 0;
    bool ok = true;
#define PUT(ch)                                                    \
    do {                                                           \
        unsigned char ch_ = (unsigned char)(ch);                   \
        if (ch_ < 0x20 || ch_ == 0x7f || n + 1 >= outsz) {         \
            ok = false;                                            \
        } else {                                                   \
            out[n++] = (char)ch_;                                  \
        }                                                          \
    } while (0)
    if (*p == '{') {
        int depth = 1;
        p++;
        while (*p != '\0' && ok) {
            if (*p == '{') {
                depth++;
            } else if (*p == '}' && --depth == 0) {
                break;
            }
            PUT(*p);
            p++;
        }
        if (*p != '}') {
            ok = false;
        } else {
            p++;
        }
    } else if (*p == '"') {
        p++;
        while (*p != '\0' && *p != '"' && ok) {
            if (*p == '\\' && p[1] != '\0') {
                p++;
            }
            PUT(*p);
            p++;
        }
        if (*p != '"') {
            ok = false;
        } else {
            p++;
        }
    } else {
        while (*p != '\0' && !is_blank(*p) && ok) {
            if (*p == '\\' && p[1] != '\0') {
                p++;
            }
            PUT(*p);
            p++;
        }
    }
#undef PUT
    if (ok && *p != '\0' && !is_blank(*p)) {
        ok = false;   /* text glued to a closing brace or quote */
    }
    out[n < outsz ? n : outsz - 1] = '\0';
    *pp = p;
    return ok ? 1 : -1;
}

void felogin_cred_wipe(te_felogin_cred *c)
{
    if (c != nullptr) {
        explicit_bzero(c, sizeof *c);
    }
}

typedef struct parse_state {
    bool have_user, have_pass, have_auto, have_noen;
} parse_state;

static void apply_line(char words[][TE_FELOGIN_SECRET_MAX + 1], size_t nw, unsigned lineno, const char *host,
                       te_felogin_cred *out, parse_state *ps)
{
    if (strcmp(words[0], "add") != 0) {
        LOG_W(TE_FELOGIN_FILE " line %u: only \"add\" lines are understood; skipped", lineno);
        return;
    }
    if (nw < 4) {
        if (nw >= 2 && (strcmp(words[1], "user") == 0 || strcmp(words[1], "password") == 0 ||
                        strcmp(words[1], "autoenable") == 0 || strcmp(words[1], "noenable") == 0)) {
            LOG_W(TE_FELOGIN_FILE " line %u: too few values; skipped", lineno);
        }
        return;
    }
    const char *d = words[1];
    if (!felogin_glob(words[2], host)) {
        return;
    }
    if (strcmp(d, "user") == 0) {
        if (!ps->have_user) {
            if (str_copy(out->user, sizeof out->user, words[3]) != TE_OK) {
                out->user[0] = '\0';
                LOG_W(TE_FELOGIN_FILE " line %u: user name longer than %d bytes; skipped", lineno, TE_SESS_USER_MAX);
                return;
            }
            ps->have_user = true;
            out->matched = true;
        }
    } else if (strcmp(d, "password") == 0) {
        if (!ps->have_pass) {
            (void)str_copy(out->pass, sizeof out->pass, words[3]);   /* words are at most this long */
            if (nw >= 5) {
                (void)str_copy(out->enable, sizeof out->enable, words[4]);
            }
            ps->have_pass = true;
            out->matched = true;
        }
    } else if (strcmp(d, "autoenable") == 0) {
        if (!ps->have_auto) {
            out->autoenable = strcmp(words[3], "0") != 0;
            ps->have_auto = true;
            out->matched = true;
        }
    } else if (strcmp(d, "noenable") == 0) {
        if (!ps->have_noen) {
            out->noenable = strcmp(words[3], "0") != 0;
            ps->have_noen = true;
            out->matched = true;
        }
    } else {
        LOG_D(TE_FELOGIN_FILE " line %u: \"add %s\" is not used by " APP_DISPLAY_NAME "; ignored", lineno, d);
    }
}

te_err felogin_parse(const char *text, size_t len, const char *host, te_felogin_cred *out)
{
    if (out == nullptr) {
        return TE_ERR_INVAL;
    }
    felogin_cred_wipe(out);
    if (text == nullptr || host == nullptr || host[0] == '\0') {
        return TE_ERR_INVAL;
    }
    parse_state ps = { 0 };
    char line[TE_FELOGIN_LINE_MAX + 1] = { 0 };
    char words[WORDS_MAX][TE_FELOGIN_SECRET_MAX + 1] = { 0 };
    unsigned lineno = 0;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && text[i] != '\n') {
            i++;
        }
        size_t ll = i - start;
        if (i < len) {
            i++;   /* the '\n' */
        }
        lineno++;
        if (ll > TE_FELOGIN_LINE_MAX) {
            LOG_W(TE_FELOGIN_FILE " line %u: longer than %d bytes; skipped", lineno, TE_FELOGIN_LINE_MAX);
            continue;
        }
        if (memchr(text + start, '\0', ll) != nullptr) {
            LOG_W(TE_FELOGIN_FILE " line %u: contains a NUL byte; skipped", lineno);
            continue;
        }
        memcpy(line, text + start, ll);
        line[ll] = '\0';
        const char *p = line;
        while (is_blank(*p)) {
            p++;
        }
        if (*p == '\0' || *p == '#') {
            continue;
        }
        size_t nw = 0;
        bool bad = false;
        while (nw < WORDS_MAX) {
            while (is_blank(*p)) {
                p++;
            }
            /* A trailing comment: ";#..." as in RANCID's Tcl, or a lone "#".
             * A value that starts with either must be put in {braces}. */
            if ((p[0] == ';' && p[1] == '#') || (p[0] == '#' && (p[1] == '\0' || is_blank(p[1])))) {
                break;
            }
            int r = next_word(&p, words[nw], sizeof words[nw]);
            if (r < 0) {
                bad = true;
                break;
            }
            if (r == 0) {
                break;
            }
            nw++;
        }
        if (bad) {
            LOG_W(TE_FELOGIN_FILE " line %u: unbalanced braces or quotes, a control character, or a value "
                  "longer than %d bytes; skipped", lineno, TE_FELOGIN_SECRET_MAX);
        } else if (nw > 0) {
            apply_line(words, nw, lineno, host, out, &ps);
        }
        explicit_bzero(words, sizeof words);
        explicit_bzero(line, sizeof line);
    }
    explicit_bzero(words, sizeof words);
    explicit_bzero(line, sizeof line);
    return TE_OK;
}

static void set_why(char *why, size_t whysz, const char *msg)
{
    if (why != nullptr && whysz > 0) {
        (void)str_copy(why, whysz, msg);
    }
}

te_err felogin_lookup(const char *path, const char *host, te_felogin_cred *out, char *why, size_t whysz)
{
    set_why(why, whysz, "");
    if (out == nullptr) {
        return TE_ERR_INVAL;
    }
    felogin_cred_wipe(out);
    if (path == nullptr || path[0] == '\0' || host == nullptr || host[0] == '\0') {
        set_why(why, whysz, "no file or host");
        return TE_ERR_INVAL;
    }
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) {
        int e = errno;
        if (e == ENOENT) {
            set_why(why, whysz, "the file does not exist");
            return TE_ERR_NOTFOUND;
        }
        if (e == ELOOP || e == EMLINK) {
            set_why(why, whysz, "it is a link; use a regular file");
            return TE_ERR_PERM;
        }
        set_why(why, whysz, strerror(e));
        return TE_ERR_IO;
    }
    te_err rc = os_private_file(fd, why, whysz);
    if (rc != TE_OK) {
        close(fd);
        return rc;
    }
    struct stat st = { 0 };
    if (fstat(fd, &st) != 0 || st.st_size < 0 || st.st_size > TE_FELOGIN_FILE_MAX) {
        close(fd);
        set_why(why, whysz, "larger than 64 KB");
        return TE_ERR_INVAL;
    }
    char *buf = te_calloc(1, (size_t)TE_FELOGIN_FILE_MAX + 1);
    if (buf == nullptr) {
        close(fd);
        set_why(why, whysz, "out of memory");
        return TE_ERR_NOMEM;
    }
    size_t total = 0;
    rc = TE_OK;
    for (;;) {
        size_t room = (size_t)TE_FELOGIN_FILE_MAX + 1 - total;
        if (room == 0) {
            break;
        }
        ssize_t n = read(fd, buf + total, room);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            rc = TE_ERR_IO;
            set_why(why, whysz, "cannot read it");
            break;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    close(fd);
    if (rc == TE_OK && total > TE_FELOGIN_FILE_MAX) {
        rc = TE_ERR_INVAL;
        set_why(why, whysz, "larger than 64 KB");
    }
    if (rc == TE_OK) {
        rc = felogin_parse(buf, total, host, out);
    }
    explicit_bzero(buf, (size_t)TE_FELOGIN_FILE_MAX + 1);
    TE_FREE(buf);
    if (rc != TE_OK) {
        felogin_cred_wipe(out);
    }
    return rc;
}

/* ------------------------------------------------------------------------- */
/* The login */

/* ASCII-lowercased copy without trailing blanks. */
static void lower_trim(const char *in, char *out, size_t outsz)
{
    size_t n = 0;
    for (; in[n] != '\0' && n + 1 < outsz; n++) {
        out[n] = (char)lower_c((unsigned char)in[n]);
    }
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) {
        n--;
    }
    out[n] = '\0';
}

static bool ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s);
    size_t b = strlen(suf);
    return a >= b && memcmp(s + a - b, suf, b) == 0;
}

static bool is_user_prompt(const char *l)
{
    return ends_with(l, "username:") || ends_with(l, "user name:") || ends_with(l, "login:") ||
           ends_with(l, "user:");
}

static bool is_pass_prompt(const char *l)
{
    return ends_with(l, "password:");
}

static bool is_hostkey(const char *l)
{
    return strstr(l, "(yes/no") != nullptr || strstr(l, "fingerprint is") != nullptr ||
           strstr(l, "host key verification failed") != nullptr ||
           strstr(l, "remote host identification has changed") != nullptr;
}

static bool is_failure(const char *l)
{
    static const char *const bad[] = {
        "authentication failed", "login invalid", "login incorrect", "access denied", "permission denied",
        "bad secrets", "bad passwords", "invalid password",
    };
    for (size_t i = 0; i < TE_ARRAY_LEN(bad); i++) {
        if (strstr(l, bad[i]) != nullptr) {
            return true;
        }
    }
    return false;
}

/* A device or shell prompt ("router>", "sw1(config)#", "user@host:~$"): its last
 * character, or 0. Banner art ("#####") and sentences are not prompts. */
static char device_prompt(const char *l)
{
    size_t n = strlen(l);
    if (n < 2 || n > 128) {
        return 0;
    }
    char c = l[n - 1];
    if (c != '>' && c != '#' && c != '$' && c != '%') {
        return 0;
    }
    if (l[n - 2] == c || l[0] == ' ' || l[0] == '\t') {
        return 0;
    }
    bool alnum = false;
    unsigned spaces = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        unsigned char ch = (unsigned char)l[i];
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            alnum = true;
        } else if (ch == ' ') {
            spaces++;
            if (l[i + 1] == ' ') {
                return 0;
            }
        }
    }
    return alnum && spaces <= 2 ? c : 0;
}

void felogin_start(te_felogin *f, const te_felogin_cred *c, bool allow_enable, uint64_t start_abs,
                   uint64_t now_ms)
{
    if (f == nullptr) {
        return;
    }
    explicit_bzero(f, sizeof *f);
    if (c != nullptr) {
        f->cred = *c;
    }
    f->state = TE_FL_ST_LOGIN;
    f->allow_enable = allow_enable;
    f->armed = start_abs > 0;
    f->armed_abs = start_abs > 0 ? start_abs - 1 : 0;
    f->next_abs = start_abs;
    f->deadline_ms = now_ms + TE_FELOGIN_TIMEOUT_MS;
}

static te_fl_action fl_abort(te_felogin *f, const char *why)
{
    f->state = TE_FL_ST_FINISHED;
    f->reason = why;
    explicit_bzero(&f->cred, sizeof f->cred);
    return TE_FL_ABORT;
}

static te_fl_action fl_done(te_felogin *f)
{
    f->state = TE_FL_ST_FINISHED;
    explicit_bzero(&f->cred, sizeof f->cred);
    return TE_FL_DONE;
}

static te_fl_action fl_send(te_felogin *f, te_fl_action a, uint64_t abs, uint64_t now_ms)
{
    f->armed = true;
    f->armed_abs = abs;
    f->deadline_ms = now_ms + TE_FELOGIN_TIMEOUT_MS;
    return a;
}

te_fl_action felogin_line(te_felogin *f, uint64_t abs, const char *text, bool cursor, uint64_t now_ms)
{
    if (f == nullptr || text == nullptr || f->state == TE_FL_ST_FINISHED) {
        return TE_FL_NONE;
    }
    if (f->armed && abs <= f->armed_abs) {
        return TE_FL_NONE;   /* the line of the last answer (its echo), or older */
    }
    char l[TE_FELOGIN_TEXT_MAX] = { 0 };
    lower_trim(text, l, sizeof l);
    if (is_hostkey(l)) {
        return fl_abort(f, "the host key needs your answer");
    }
    bool sent = f->sent_user || f->sent_pass || f->sent_enable;
    if (sent && is_failure(l)) {
        return fl_abort(f, f->state == TE_FL_ST_ENABLE ? "enable was refused" : "the login was refused");
    }
    if (!cursor) {
        return TE_FL_NONE;
    }
    if (f->state == TE_FL_ST_LOGIN) {
        if (is_user_prompt(l)) {
            if (f->sent_user || f->sent_pass) {
                return fl_abort(f, "the login was refused");
            }
            if (f->cred.user[0] == '\0') {
                return fl_abort(f, "no user name for this host");
            }
            f->sent_user = true;
            return fl_send(f, TE_FL_SEND_USER, abs, now_ms);
        }
        if (is_pass_prompt(l)) {
            if (f->sent_pass) {
                return fl_abort(f, "the password was refused");
            }
            if (f->cred.pass[0] == '\0') {
                return fl_abort(f, "no password for this host");
            }
            f->sent_pass = true;
            return fl_send(f, TE_FL_SEND_PASS, abs, now_ms);
        }
        char c = device_prompt(l);
        if (c == 0) {
            return TE_FL_NONE;
        }
        if (c == '>' && f->allow_enable && f->cred.enable[0] != '\0' && !f->cred.autoenable && !f->cred.noenable) {
            f->state = TE_FL_ST_ENABLE;
            f->sent_enable = true;
            return fl_send(f, TE_FL_SEND_ENABLE, abs, now_ms);
        }
        return fl_done(f);
    }
    /* TE_FL_ST_ENABLE */
    if (is_pass_prompt(l)) {
        if (f->sent_enable_pass) {
            return fl_abort(f, "the enable password was refused");
        }
        f->sent_enable_pass = true;
        return fl_send(f, TE_FL_SEND_ENABLE_PASS, abs, now_ms);
    }
    char c = device_prompt(l);
    if (c == '#') {
        return fl_done(f);
    }
    if (c != 0) {
        return fl_abort(f, "enable was refused");
    }
    return TE_FL_NONE;
}

te_fl_action felogin_tick(te_felogin *f, uint64_t now_ms)
{
    if (f == nullptr || f->state == TE_FL_ST_FINISHED) {
        return TE_FL_NONE;
    }
    if (now_ms >= f->deadline_ms) {
        return fl_abort(f, "no login prompt in time");
    }
    return TE_FL_NONE;
}

const char *felogin_answer(const te_felogin *f, te_fl_action a)
{
    if (f == nullptr) {
        return "";
    }
    switch (a) {
    case TE_FL_SEND_USER:        return f->cred.user;
    case TE_FL_SEND_PASS:        return f->cred.pass;
    case TE_FL_SEND_ENABLE:      return "enable";
    case TE_FL_SEND_ENABLE_PASS: return f->cred.enable;
    case TE_FL_NONE:
    case TE_FL_DONE:
    case TE_FL_ABORT:
    default:                     return "";
    }
}

const char *felogin_reason(const te_felogin *f)
{
    return f != nullptr && f->reason != nullptr ? f->reason : "stopped";
}

void felogin_free(te_felogin **f)
{
    if (f == nullptr || *f == nullptr) {
        return;
    }
    explicit_bzero(*f, sizeof **f);
    TE_FREE(*f);
}
