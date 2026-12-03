/* FeLogin: .feloginrc parsing, the file's safety checks and the login state machine. */

#include "sessions/felogin.h"
#ifdef _WIN32
#include <aclapi.h>
#endif

static void test_felogin_glob(void)
{
    CHECK(felogin_glob("*", "anything"));
    CHECK(felogin_glob("core-*.lab", "CORE-1.lab"));
    CHECK(felogin_glob("10.1.*", "10.1.2.3"));
    CHECK(!felogin_glob("10.1.*", "10.10.1.1"));
    CHECK(felogin_glob("sw?", "sw1"));
    CHECK(!felogin_glob("sw?", "sw12"));
    CHECK(felogin_glob("sw[0-9]", "sw5"));
    CHECK(felogin_glob("SW[A-C]x", "swbX"));
    CHECK(!felogin_glob("sw[!0-9]", "sw5"));
    CHECK(felogin_glob("sw[!0-9]", "swa"));
    CHECK(felogin_glob("sw[abc", "sw[abc"));       /* no ']': a literal '[' */
    CHECK(felogin_glob("[]]x", "]x"));
    CHECK(felogin_glob("a*b*c", "axxbyyc"));
    CHECK(!felogin_glob("a*b*c", "axxbyy"));
    CHECK(felogin_glob("", ""));
    CHECK(!felogin_glob("", "x"));
    CHECK(!felogin_glob(nullptr, "x"));
    /* Many stars against a long miss stays fast (no exponential backtracking). */
    CHECK(!felogin_glob("*a*a*a*a*a*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
}

static const char fl_sample[] =
    "# FeLogin test file\r\n"
    "   # an indented comment\n"
    "\n"
    "add user      core-*.lab     netops\n"
    "add password  core-*.lab     {Login 123} {En{a}ble}\n"
    "add password  core-1.lab     {second}\n"
    "add user      long*          aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
    "add user      *              admin\r\n"
    "add password  10.1.*         \"Se\\\"cret\"\n"
    "add autoenable fw-*          1\n"
    "add noenable  lab-*          1\n"
    "add method    *              {ssh telnet}\n"
    "add cyphertype *             aes128-ctr\n"
    "include {/etc/other}\n"
    "add password  bad*           {unterminated\n"
    "add password  glued*         {a}b\n"
    "add password  ctl*           {a\x01" "b}\n"
    "add password  short*\n"
    "add password  *              fallback\n";

static void test_felogin_parse(void)
{
    te_felogin_cred c;
    size_t len = sizeof fl_sample - 1;

    CHECK(felogin_parse(fl_sample, len, "core-1.lab", &c) == TE_OK);
    CHECK(c.matched);
    CHECK(strcmp(c.user, "netops") == 0);
    CHECK(strcmp(c.pass, "Login 123") == 0);           /* first match wins over "second" */
    CHECK(strcmp(c.enable, "En{a}ble") == 0);          /* nested braces kept */
    CHECK(!c.autoenable && !c.noenable);

    CHECK(felogin_parse(fl_sample, len, "10.1.2.3", &c) == TE_OK);
    CHECK(strcmp(c.user, "admin") == 0);
    CHECK(strcmp(c.pass, "Se\"cret") == 0);            /* quotes with a backslash escape */
    CHECK(c.enable[0] == '\0');

    CHECK(felogin_parse(fl_sample, len, "FW-1", &c) == TE_OK);
    CHECK(c.autoenable && strcmp(c.pass, "fallback") == 0);
    CHECK(felogin_parse(fl_sample, len, "lab-9", &c) == TE_OK);
    CHECK(c.noenable && !c.autoenable);

    /* A user name too long is skipped; the next matching line applies. */
    CHECK(felogin_parse(fl_sample, len, "longhost", &c) == TE_OK);
    CHECK(strcmp(c.user, "admin") == 0);

    /* Broken lines are skipped, never half-used. */
    CHECK(felogin_parse(fl_sample, len, "badhost", &c) == TE_OK && strcmp(c.pass, "fallback") == 0);
    CHECK(felogin_parse(fl_sample, len, "gluedhost", &c) == TE_OK && strcmp(c.pass, "fallback") == 0);
    CHECK(felogin_parse(fl_sample, len, "ctlhost", &c) == TE_OK && strcmp(c.pass, "fallback") == 0);
    CHECK(felogin_parse(fl_sample, len, "shorthost", &c) == TE_OK && strcmp(c.pass, "fallback") == 0);

    /* Nothing for the host. */
    static const char only[] = "add user sw* bob\n";
    CHECK(felogin_parse(only, sizeof only - 1, "router", &c) == TE_OK && !c.matched && c.user[0] == '\0');

    /* No CR, LF or other control character can reach a value. */
    static const char cr[] = "add password * {a\rb}\n";
    CHECK(felogin_parse(cr, sizeof cr - 1, "x", &c) == TE_OK && c.pass[0] == '\0');
    static const char nul[] = "add password * a\0b\nadd user * ok\n";
    CHECK(felogin_parse(nul, sizeof nul - 1, "x", &c) == TE_OK && c.pass[0] == '\0' && strcmp(c.user, "ok") == 0);

    /* Over-long lines and values. */
    char big[2400] = { 0 };
    (void)str_copy(big, sizeof big, "add password * ");
    size_t bl = strlen(big);
    memset(big + bl, 'x', 1500);
    big[bl + 1500] = '\n';
    CHECK(felogin_parse(big, bl + 1501, "x", &c) == TE_OK && !c.matched);
    char longval[400] = { 0 };
    (void)str_copy(longval, sizeof longval, "add password * ");
    size_t lv = strlen(longval);
    memset(longval + lv, 'y', 300);
    CHECK(felogin_parse(longval, lv + 300, "x", &c) == TE_OK && !c.matched);   /* last line, no newline */

    /* Trailing comments: ";#" (RANCID/Tcl) or a lone "#" ends the line. */
    static const char tc[] =
        "add password  fw-*   {Pass}   ;# firewalls\n"
        "add password  sw-*   Pass2 En2 # switches\n"
        "add password  rt-*   Pass3;#glued\n"   /* only a word that starts with ;# */
        "add password  h-*    {#hash} {;#semi}\n"
        "add autoenable fw-*  1 ;#\n"
        "add user      *      bob;# also a value\n";
    CHECK(felogin_parse(tc, sizeof tc - 1, "fw-1", &c) == TE_OK);
    CHECK(strcmp(c.pass, "Pass") == 0 && c.enable[0] == '\0' && c.autoenable);
    CHECK(felogin_parse(tc, sizeof tc - 1, "sw-1", &c) == TE_OK);
    CHECK(strcmp(c.pass, "Pass2") == 0 && strcmp(c.enable, "En2") == 0);
    CHECK(felogin_parse(tc, sizeof tc - 1, "rt-1", &c) == TE_OK);
    CHECK(strcmp(c.pass, "Pass3;#glued") == 0 && c.enable[0] == '\0');
    CHECK(felogin_parse(tc, sizeof tc - 1, "h-1", &c) == TE_OK);
    CHECK(strcmp(c.pass, "#hash") == 0 && strcmp(c.enable, ";#semi") == 0);
    CHECK(strcmp(c.user, "bob;#") == 0);

    CHECK(felogin_parse(fl_sample, len, "", &c) == TE_ERR_INVAL);
    CHECK(felogin_parse(nullptr, 0, "x", &c) == TE_ERR_INVAL);
    felogin_cred_wipe(&c);
}

static void test_felogin_path(void)
{
    char out[TE_PATH_MAX] = { 0 };
#ifdef _WIN32
    CHECK(felogin_path("C:/creds/fe.rc", nullptr, out, sizeof out) == TE_OK && strcmp(out, "C:/creds/fe.rc") == 0);
    CHECK(felogin_path(nullptr, "C:\\Users\\me\\ft\\config.ini", out, sizeof out) == TE_OK &&
          strcmp(out, "C:\\Users\\me\\ft/.feloginrc") == 0);
#else
    CHECK(felogin_path("/etc/fe.rc", nullptr, out, sizeof out) == TE_OK && strcmp(out, "/etc/fe.rc") == 0);
    CHECK(felogin_path(nullptr, "/home/u/ft/config.ini", out, sizeof out) == TE_OK &&
          strcmp(out, "/home/u/ft/.feloginrc") == 0);
    CHECK(felogin_path("", "/config.ini", out, sizeof out) == TE_OK && strcmp(out, "/.feloginrc") == 0);
#endif
    CHECK(felogin_path("relative.rc", nullptr, out, sizeof out) == TE_ERR_INVAL && out[0] == '\0');
    CHECK(felogin_path(nullptr, "config.ini", out, sizeof out) == TE_OK && strcmp(out, "./.feloginrc") == 0);
    char dir[TE_PATH_MAX] = { 0 };
    char want[TE_PATH_MAX] = { 0 };
    if (paths_config_dir(dir, sizeof dir) == TE_OK && str_fmt(want, sizeof want, "%s/.feloginrc", dir) == TE_OK) {
        CHECK(felogin_path(nullptr, nullptr, out, sizeof out) == TE_OK && strcmp(out, want) == 0);
    }
    char tiny[8] = { 0 };
    CHECK(felogin_path("/a/very/long/path", nullptr, tiny, sizeof tiny) != TE_OK);
}

static bool fl_write(const char *path, const char *text, size_t len)
{
    FILE *fp = fopen(path, "wb");
    if (fp == nullptr) {
        return false;
    }
    bool ok = fwrite(text, 1, len, fp) == len;
    return fclose(fp) == 0 && ok;
}

static void test_felogin_file(void)
{
    char dir[512] = { 0 };
    if (tmp_template(dir, sizeof dir, "te-felogin")[0] == '\0' || mkdtemp(dir) == nullptr) {
        CHECK(!"mkdtemp");
        return;
    }
    char path[600] = { 0 };
    CHECK(str_fmt(path, sizeof path, "%s/.feloginrc", dir) == TE_OK);
    te_felogin_cred c;
    char why[96] = { 0 };

    CHECK(felogin_lookup(path, "core-1.lab", &c, why, sizeof why) == TE_ERR_NOTFOUND);
    CHECK(fl_write(path, fl_sample, sizeof fl_sample - 1));
#ifndef _WIN32
    static const struct { mode_t mode; te_err want; } modes[] = {
        { 0600, TE_OK }, { 0400, TE_OK }, { 0640, TE_ERR_PERM }, { 0644, TE_ERR_PERM }, { 0604, TE_ERR_PERM },
        { 0660, TE_ERR_PERM }, { 0700, TE_ERR_PERM }, { 0610, TE_ERR_PERM }, { 04600, TE_ERR_PERM },
    };
    for (size_t i = 0; i < TE_ARRAY_LEN(modes); i++) {
        CHECK(chmod(path, modes[i].mode) == 0);
        te_err rc = felogin_lookup(path, "core-1.lab", &c, why, sizeof why);
        CHECK(rc == modes[i].want);
        if (rc == TE_OK) {
            CHECK(c.matched && strcmp(c.pass, "Login 123") == 0);
        } else {
            CHECK(!c.matched && c.pass[0] == '\0' && strstr(why, "chmod 600") != nullptr);
        }
    }
    CHECK(chmod(path, 0600) == 0);
    /* A symlink to a private file is refused: whoever controls the link chooses the file. */
    char link[640] = { 0 };
    CHECK(str_fmt(link, sizeof link, "%s/link", dir) == TE_OK && symlink(path, link) == 0);
    CHECK(felogin_lookup(link, "core-1.lab", &c, why, sizeof why) == TE_ERR_PERM);
    (void)unlink(link);
    /* A directory is not a credentials file. */
    CHECK(felogin_lookup(dir, "core-1.lab", &c, why, sizeof why) == TE_ERR_PERM);
    /* Over 64 KB is refused. */
    char bigp[640] = { 0 };
    CHECK(str_fmt(bigp, sizeof bigp, "%s/big", dir) == TE_OK);
    char *big = te_calloc(1, TE_FELOGIN_FILE_MAX + 2);
    if (big != nullptr) {
        memset(big, '#', TE_FELOGIN_FILE_MAX + 1);
        CHECK(fl_write(bigp, big, TE_FELOGIN_FILE_MAX + 1) && chmod(bigp, 0600) == 0);
        CHECK(felogin_lookup(bigp, "x", &c, why, sizeof why) == TE_ERR_INVAL);
        TE_FREE(big);
    }
    (void)unlink(bigp);
#else
    /* A new file in %TEMP% inherits ACL entries for SYSTEM and Administrators: refused. */
    te_err rc = felogin_lookup(path, "core-1.lab", &c, why, sizeof why);
    CHECK(rc == TE_ERR_PERM || rc == TE_ERR_SYS);
    CHECK(!c.matched);
    /* The same file with a protected ACL that names only this user is accepted. */
    HANDLE tok = nullptr;
    uint8_t tu_buf[256] = { 0 };
    DWORD need = 0;
    bool have_sid = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) &&
                    GetTokenInformation(tok, TokenUser, tu_buf, sizeof tu_buf, &need);
    if (tok != nullptr) {
        CloseHandle(tok);
    }
    CHECK(have_sid);
    if (have_sid) {
        PSID me = ((TOKEN_USER *)(void *)tu_buf)->User.Sid;
        uint8_t acl_buf[256] = { 0 };
        PACL acl = (PACL)(void *)acl_buf;
        wchar_t *wpath = te_w_widen(path);
        bool ok = wpath != nullptr && InitializeAcl(acl, sizeof acl_buf, ACL_REVISION) &&
                  AddAccessAllowedAce(acl, ACL_REVISION, FILE_ALL_ACCESS, me) &&
                  SetNamedSecurityInfoW(wpath, SE_FILE_OBJECT,
                                        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
                                        nullptr, acl, nullptr) == ERROR_SUCCESS;
        CHECK(ok);
        /* Wine keeps an inherited SYSTEM entry even on a protected ACL, so only real
         * Windows can show the accepting side. */
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        bool wine = ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr;
        if (ok && !wine) {
            rc = felogin_lookup(path, "core-1.lab", &c, why, sizeof why);
            CHECK(rc == TE_OK && c.matched && strcmp(c.pass, "Login 123") == 0);
        }
        TE_FREE(wpath);
    }
#endif
    (void)unlink(path);
    (void)rmdir(dir);
    felogin_cred_wipe(&c);
}

/* Feed a line and return the action. */
static te_fl_action fl_feed(te_felogin *f, uint64_t abs, const char *text, bool cursor)
{
    return felogin_line(f, abs, text, cursor, 1000);
}

static void test_felogin_machine(void)
{
    te_felogin f;
    te_felogin_cred cred = { .user = "admin", .pass = "P4ss", .enable = "En4ble" };

    /* Telnet to IOS: user, password, enable. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "User Access Verification", false) == TE_FL_NONE);
    CHECK(fl_feed(&f, 1, "", false) == TE_FL_NONE);
    CHECK(fl_feed(&f, 2, "Username:", true) == TE_FL_SEND_USER);
    CHECK(strcmp(felogin_answer(&f, TE_FL_SEND_USER), "admin") == 0);
    CHECK(fl_feed(&f, 2, "Username: admin", true) == TE_FL_NONE);   /* its own echo */
    CHECK(fl_feed(&f, 3, "Password: ", true) == TE_FL_SEND_PASS);
    CHECK(strcmp(felogin_answer(&f, TE_FL_SEND_PASS), "P4ss") == 0);
    CHECK(fl_feed(&f, 3, "Password:", true) == TE_FL_NONE);         /* the same prompt, read again */
    CHECK(fl_feed(&f, 4, "", true) == TE_FL_NONE);
    CHECK(fl_feed(&f, 5, "router>", true) == TE_FL_SEND_ENABLE);
    CHECK(strcmp(felogin_answer(&f, TE_FL_SEND_ENABLE), "enable") == 0);
    CHECK(fl_feed(&f, 5, "router>enable", true) == TE_FL_NONE);
    CHECK(fl_feed(&f, 6, "Password:", true) == TE_FL_SEND_ENABLE_PASS);
    CHECK(strcmp(felogin_answer(&f, TE_FL_SEND_ENABLE_PASS), "En4ble") == 0);
    CHECK(fl_feed(&f, 7, "router#", true) == TE_FL_DONE);
    CHECK(felogin_answer(&f, TE_FL_SEND_PASS)[0] == '\0');           /* secrets wiped when done */
    CHECK(fl_feed(&f, 8, "Password:", true) == TE_FL_NONE);         /* finished: nothing more */

    /* SSH: the password is refused; the second prompt is never answered. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "admin@10.0.0.1's password:", true) == TE_FL_SEND_PASS);
    CHECK(fl_feed(&f, 1, "Permission denied, please try again.", false) == TE_FL_ABORT);
    CHECK(strstr(felogin_reason(&f), "refused") != nullptr);
    CHECK(felogin_answer(&f, TE_FL_SEND_PASS)[0] == '\0');
    /* ... also when the error scrolled away and only the new prompt is seen. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Password:", true) == TE_FL_SEND_PASS);
    CHECK(fl_feed(&f, 4, "Password:", true) == TE_FL_ABORT);
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Password:", true) == TE_FL_SEND_PASS);
    CHECK(fl_feed(&f, 2, "Username:", true) == TE_FL_ABORT);

    /* A host key question is the user's to answer. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Are you sure you want to continue connecting (yes/no/[fingerprint])?", true) ==
          TE_FL_ABORT);
    CHECK(strstr(felogin_reason(&f), "host key") != nullptr);
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "@    WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!     @", false) == TE_FL_ABORT);

    /* A banner saying "access denied" before anything was typed is just a banner;
     * banner art is not a prompt. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Unauthorized access denied. All activity is logged.", false) == TE_FL_NONE);
    CHECK(fl_feed(&f, 1, "##########################", true) == TE_FL_NONE);
    CHECK(fl_feed(&f, 1, "   Welcome to the lab #", true) == TE_FL_NONE);
    CHECK(fl_feed(&f, 1, "This is a long sentence that ends in a >", true) == TE_FL_NONE);
    CHECK(fl_feed(&f, 2, "Password:", true) == TE_FL_SEND_PASS);

    /* autoenable / noenable / Juniper / no enable password: done at the first prompt. */
    te_felogin_cred ae = cred;
    ae.autoenable = true;
    felogin_start(&f, &ae, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Password:", true) == TE_FL_SEND_PASS);
    CHECK(fl_feed(&f, 1, "fw1>", true) == TE_FL_DONE);
    felogin_start(&f, &cred, false, 0, 1000);
    CHECK(fl_feed(&f, 0, "Password:", true) == TE_FL_SEND_PASS);
    CHECK(fl_feed(&f, 1, "admin@mx1>", true) == TE_FL_DONE);
    te_felogin_cred ne = cred;
    ne.enable[0] = '\0';
    felogin_start(&f, &ne, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Password:", true) == TE_FL_SEND_PASS);
    CHECK(fl_feed(&f, 1, "router>", true) == TE_FL_DONE);
    /* Privilege 15 users land in enable mode already. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Password:", true) == TE_FL_SEND_PASS);
    CHECK(fl_feed(&f, 1, "sw1(config)#", true) == TE_FL_DONE);
    /* A shared SSH login: no prompt at all, straight to the device. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "leaf1>", true) == TE_FL_SEND_ENABLE);
    /* Linux prompts end it too. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "[admin@srv1 ~]$", true) == TE_FL_DONE);

    /* Enable refused. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "router>", true) == TE_FL_SEND_ENABLE);
    CHECK(fl_feed(&f, 1, "Password:", true) == TE_FL_SEND_ENABLE_PASS);
    CHECK(fl_feed(&f, 2, "% Access denied", false) == TE_FL_ABORT);
    CHECK(strstr(felogin_reason(&f), "enable") != nullptr);
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "router>", true) == TE_FL_SEND_ENABLE);
    CHECK(fl_feed(&f, 1, "Password:", true) == TE_FL_SEND_ENABLE_PASS);
    CHECK(fl_feed(&f, 3, "Password:", true) == TE_FL_ABORT);
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "router>", true) == TE_FL_SEND_ENABLE);
    CHECK(fl_feed(&f, 2, "router>", true) == TE_FL_ABORT);

    /* Nothing to answer with. */
    te_felogin_cred nouser = cred;
    nouser.user[0] = '\0';
    felogin_start(&f, &nouser, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "Username:", true) == TE_FL_ABORT);
    te_felogin_cred nopass = cred;
    nopass.pass[0] = '\0';
    felogin_start(&f, &nopass, true, 0, 1000);
    CHECK(fl_feed(&f, 0, "login:", true) == TE_FL_SEND_USER);
    CHECK(fl_feed(&f, 1, "Password:", true) == TE_FL_ABORT);

    /* A reconnected pane: its old lines are never read. */
    felogin_start(&f, &cred, true, 10, 1000);
    CHECK(fl_feed(&f, 5, "Password:", true) == TE_FL_NONE);
    CHECK(fl_feed(&f, 9, "Password:", true) == TE_FL_NONE);
    CHECK(fl_feed(&f, 10, "Password:", true) == TE_FL_SEND_PASS);

    /* No progress for 30 s stops it; an answer restarts the clock. */
    felogin_start(&f, &cred, true, 0, 1000);
    CHECK(felogin_tick(&f, 1000 + TE_FELOGIN_TIMEOUT_MS - 1) == TE_FL_NONE);
    CHECK(felogin_line(&f, 0, "Password:", true, 20000) == TE_FL_SEND_PASS);
    CHECK(felogin_tick(&f, 1000 + TE_FELOGIN_TIMEOUT_MS + 5) == TE_FL_NONE);
    CHECK(felogin_tick(&f, 20000 + TE_FELOGIN_TIMEOUT_MS) == TE_FL_ABORT);
    CHECK(felogin_answer(&f, TE_FL_SEND_PASS)[0] == '\0');

    /* felogin_free wipes and frees. */
    te_felogin *hp = te_calloc(1, sizeof *hp);
    if (hp != nullptr) {
        felogin_start(hp, &cred, true, 0, 0);
        felogin_free(&hp);
        CHECK(hp == nullptr);
    }
    felogin_free(&hp);   /* nullptr is fine */
    explicit_bzero(&f, sizeof f);
}

static void test_felogin_config(void)
{
    te_config c;
    config_defaults(&c);
    CHECK(!c.felogin && c.felogin_file[0] == '\0');   /* off unless asked for */
}

static void test_felogin_all(void)
{
    test_felogin_glob();
    test_felogin_parse();
    test_felogin_path();
    test_felogin_file();
    test_felogin_machine();
    test_felogin_config();
}
