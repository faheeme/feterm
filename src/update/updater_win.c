/*
 * Windows update worker: WinHTTP (system TLS and certificate store, the
 * system proxy) for the GitLab API and the release files, BCrypt for
 * SHA-256, and CreateProcessW for the installer.
 *
 * Every request goes to https://gitlab.com; the final URL after redirects
 * must still be https://gitlab.com, or the answer is thrown away. Sizes are
 * capped before anything is stored. The installer is written to a new folder
 * under %LOCALAPPDATA%\FeTerm\updates (never Downloads or the current
 * directory, so no DLL can be planted beside it), hashed while it streams to
 * disk, and must match SHA256SUMS from the same release before it can run.
 */
#include "update/updater.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <string.h>

#include "app_name.h"
#include "config/paths.h"
#include "util/log.h"
#include "util/mem.h"
#include "util/os.h"
#include "util/str.h"

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4   /* Windows 8.1+; older MinGW headers lack it */
#endif

#define APP_GUID        L"{6F0D3C9E-4B1A-4E57-9C2B-8A7E5D1F3B64}"
#define UNINSTALL_KEY   L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" APP_GUID L"_is1"

typedef enum { JOB_NONE, JOB_CHECK, JOB_DOWNLOAD } job_kind;

struct te_updater {
    SRWLOCK        lock;
    volatile LONG  cancel;          /* set when FeTerm closes: a download stops at the next chunk */
    HANDLE         thread;
    job_kind       job;
    bool           running;
    te_upd_status  status;          /* result waiting for updater_poll */
    te_version     version;         /* AVAILABLE / the download's version */
    char           message[200];
    wchar_t        setup[MAX_PATH * 2];   /* verified installer, READY */
    bool           have_setup;
};

bool updater_supported(void)
{
    return true;
}

/* ------------------------------------------------------------------------- */
/* HTTPS */

typedef struct sink {
    uint8_t           *buf;        /* memory sink (nullptr: file sink) */
    size_t             len, cap;
    HANDLE             file;
    BCRYPT_HASH_HANDLE hash;
    size_t             max;
    size_t             total;
    volatile LONG     *cancel;
} sink;

static bool final_url_ok(HINTERNET req)
{
    DWORD size = 0;
    (void)WinHttpQueryOption(req, WINHTTP_OPTION_URL, nullptr, &size);
    if (size == 0 || size > 8192) {
        return false;
    }
    wchar_t *url = te_calloc(size / sizeof(wchar_t) + 1, sizeof(wchar_t));
    if (url == nullptr) {
        return false;
    }
    bool ok = false;
    if (WinHttpQueryOption(req, WINHTTP_OPTION_URL, url, &size)) {
        wchar_t host[256] = { 0 };
        URL_COMPONENTS uc = { .dwStructSize = sizeof uc, .lpszHostName = host, .dwHostNameLength = 255 };
        ok = WinHttpCrackUrl(url, 0, 0, &uc) && uc.nScheme == INTERNET_SCHEME_HTTPS &&
             _wcsicmp(host, L"" TE_UPD_HOST) == 0;
    }
    TE_FREE(url);
    return ok;
}

static te_err sink_put(sink *s, const uint8_t *data, size_t n)
{
    if (n > s->max - s->total) {
        return TE_ERR_RANGE;
    }
    s->total += n;
    if (s->buf != nullptr) {
        memcpy(s->buf + s->len, data, n);
        s->len += n;
        return TE_OK;
    }
    if (s->hash != nullptr && !BCRYPT_SUCCESS(BCryptHashData(s->hash, (PUCHAR)(uintptr_t)data, (ULONG)n, 0))) {
        return TE_ERR_SYS;
    }
    DWORD w = 0;
    return WriteFile(s->file, data, (DWORD)n, &w, nullptr) && w == n ? TE_OK : TE_ERR_IO;
}

/* GET https://gitlab.com<path> into s. */
static te_err https_get(const char *path, sink *s)
{
    wchar_t *wpath = te_w_widen(path);
    if (wpath == nullptr) {
        return TE_ERR_NOMEM;
    }
    te_err rc = TE_ERR_IO;
    HINTERNET ses = WinHttpOpen(L"" APP_DISPLAY_NAME "/" APP_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (ses != nullptr) {
        (void)WinHttpSetTimeouts(ses, 15000, 15000, 30000, 30000);
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
        protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
        (void)WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    }
    HINTERNET con = ses != nullptr ? WinHttpConnect(ses, L"" TE_UPD_HOST, INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    HINTERNET req = con != nullptr ? WinHttpOpenRequest(con, L"GET", wpath, nullptr, WINHTTP_NO_REFERER,
                                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                   : nullptr;
    if (req != nullptr) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        (void)WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy);
    }
    if (req != nullptr && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD code = 0;
        DWORD sz = sizeof code;
        if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                 &code, &sz, WINHTTP_NO_HEADER_INDEX) ||
            code != 200) {
            rc = code == 404 ? TE_ERR_NOTFOUND : TE_ERR_IO;
        } else if (!final_url_ok(req)) {
            LOG_W("update: the server redirected away from https://" TE_UPD_HOST "; ignored");
            rc = TE_ERR_PERM;
        } else {
            rc = TE_OK;
            uint8_t chunk[16384];
            for (;;) {
                DWORD got = 0;
                if (s->cancel != nullptr && InterlockedCompareExchange(s->cancel, 0, 0) != 0) {
                    rc = TE_ERR_IO;
                    break;
                }
                if (!WinHttpReadData(req, chunk, sizeof chunk, &got)) {
                    rc = TE_ERR_IO;
                    break;
                }
                if (got == 0) {
                    break;
                }
                rc = sink_put(s, chunk, got);
                if (rc != TE_OK) {
                    break;
                }
            }
        }
    }
    if (req != nullptr) WinHttpCloseHandle(req);
    if (con != nullptr) WinHttpCloseHandle(con);
    if (ses != nullptr) WinHttpCloseHandle(ses);
    TE_FREE(wpath);
    return rc;
}

static te_err get_small(te_updater *u, const char *path, size_t max, uint8_t **out, size_t *len)
{
    sink s = { .max = max, .cancel = &u->cancel };
    s.buf = te_calloc(max + 1, 1);
    if (s.buf == nullptr) {
        return TE_ERR_NOMEM;
    }
    te_err rc = https_get(path, &s);
    if (rc != TE_OK) {
        TE_FREE(s.buf);
        return rc;
    }
    *out = s.buf;
    *len = s.len;
    return TE_OK;
}

/* ------------------------------------------------------------------------- */
/* Jobs */

static void finish(te_updater *u, te_upd_status st, const char *msg)
{
    AcquireSRWLockExclusive(&u->lock);
    u->status = st;
    (void)str_copy(u->message, sizeof u->message, msg != nullptr ? msg : "");
    u->running = false;
    ReleaseSRWLockExclusive(&u->lock);
}

static const char *net_error(te_err rc)
{
    switch (rc) {
    case TE_ERR_NOTFOUND: return "The release was not found on the server";
    case TE_ERR_PERM:     return "The server answered from an unexpected address";
    case TE_ERR_RANGE:    return "The server sent more than expected";
    default:              return "Could not reach gitlab.com";
    }
}

static void run_check(te_updater *u)
{
    uint8_t *body = nullptr;
    size_t len = 0;
    te_err rc = get_small(u, TE_UPD_API_PATH, TE_UPD_API_MAX, &body, &len);
    if (rc != TE_OK) {
        finish(u, TE_UPD_FAILED, net_error(rc));
        return;
    }
    te_version latest = { 0 };
    te_version mine = { 0 };
    bool ok = update_tag_from_json((const char *)body, len, &latest);
    TE_FREE(body);
    if (!ok || !update_parse_version(APP_VERSION, &mine)) {
        finish(u, TE_UPD_FAILED, "The release information could not be read");
        return;
    }
    AcquireSRWLockExclusive(&u->lock);
    u->version = latest;
    ReleaseSRWLockExclusive(&u->lock);
    finish(u, update_version_cmp(&latest, &mine) > 0 ? TE_UPD_AVAILABLE : TE_UPD_CURRENT, nullptr);
}

/* <LOCALAPPDATA>/<app>/updates, created if needed. */
static te_err updates_dir(char *out, size_t outsz)
{
    char base[TE_PATH_MAX] = { 0 };
    te_err rc = os_local_data_base(base, sizeof base);
    if (rc == TE_OK) rc = str_fmt(out, outsz, "%s/%s", base, APP_DIR_NAME);
    if (rc != TE_OK) {
        return rc;
    }
    wchar_t *w = te_w_widen(out);
    if (w == nullptr) return TE_ERR_NOMEM;
    (void)CreateDirectoryW(w, nullptr);
    TE_FREE(w);
    rc = str_append(out, outsz, "/updates");
    if (rc != TE_OK) {
        return rc;
    }
    w = te_w_widen(out);
    if (w == nullptr) return TE_ERR_NOMEM;
    bool ok = CreateDirectoryW(w, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
    DWORD attr = GetFileAttributesW(w);
    TE_FREE(w);
    /* A planted link or file in its place is refused. */
    if (!ok || attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return TE_ERR_PERM;
    }
    return TE_OK;
}

/* Remove installers left from earlier updates: only feterm-*-setup.exe inside our own sub-folders. */
static void clean_old(const char *dir)
{
    char pat[TE_PATH_MAX] = { 0 };
    if (str_fmt(pat, sizeof pat, "%s/*", dir) != TE_OK) return;
    wchar_t *wpat = te_w_widen(pat);
    if (wpat == nullptr) return;
    WIN32_FIND_DATAW fd = { 0 };
    HANDLE h = FindFirstFileW(wpat, &fd);
    TE_FREE(wpat);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            fd.cFileName[0] == L'.') {
            continue;
        }
        char *name = te_w_narrow(fd.cFileName);
        char sub[TE_PATH_MAX] = { 0 };
        char inner[TE_PATH_MAX] = { 0 };
        if (name != nullptr && strlen(name) == 32 && str_fmt(sub, sizeof sub, "%s/%s", dir, name) == TE_OK &&
            str_fmt(inner, sizeof inner, "%s/feterm-*-setup.exe", sub) == TE_OK) {
            wchar_t *wi = te_w_widen(inner);
            WIN32_FIND_DATAW f2 = { 0 };
            HANDLE h2 = wi != nullptr ? FindFirstFileW(wi, &f2) : INVALID_HANDLE_VALUE;
            if (h2 != INVALID_HANDLE_VALUE) {
                do {
                    char *fn = te_w_narrow(f2.cFileName);
                    char full[TE_PATH_MAX] = { 0 };
                    if (fn != nullptr && str_fmt(full, sizeof full, "%s/%s", sub, fn) == TE_OK) {
                        wchar_t *wf = te_w_widen(full);
                        if (wf != nullptr) (void)DeleteFileW(wf);
                        TE_FREE(wf);
                    }
                    TE_FREE(fn);
                } while (FindNextFileW(h2, &f2));
                FindClose(h2);
            }
            TE_FREE(wi);
            wchar_t *ws = te_w_widen(sub);
            if (ws != nullptr) (void)RemoveDirectoryW(ws);   /* only succeeds when empty */
            TE_FREE(ws);
        }
        TE_FREE(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void run_download(te_updater *u)
{
    te_version v = { 0 };
    AcquireSRWLockShared(&u->lock);
    v = u->version;
    ReleaseSRWLockShared(&u->lock);

    char setup_name[96] = { 0 };
    char path[256] = { 0 };
    uint8_t want[32] = { 0 };
    uint8_t *sums = nullptr;
    size_t sums_len = 0;
    if (update_setup_name(&v, setup_name, sizeof setup_name) != TE_OK ||
        update_download_path(&v, "SHA256SUMS", path, sizeof path) != TE_OK) {
        finish(u, TE_UPD_FAILED, "Bad version");
        return;
    }
    te_err rc = get_small(u, path, TE_UPD_SUMS_MAX, &sums, &sums_len);
    if (rc != TE_OK) {
        finish(u, TE_UPD_FAILED, net_error(rc));
        return;
    }
    bool have_sum = update_sum_for((const char *)sums, sums_len, setup_name, want);
    TE_FREE(sums);
    if (!have_sum) {
        finish(u, TE_UPD_FAILED, "The release has no checksum for the installer");
        return;
    }

    /* A new private folder with a random name. */
    char dir[TE_PATH_MAX] = { 0 };
    uint8_t rnd[16] = { 0 };
    if (updates_dir(dir, sizeof dir) != TE_OK ||
        !BCRYPT_SUCCESS(BCryptGenRandom(nullptr, rnd, sizeof rnd, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        finish(u, TE_UPD_FAILED, "Could not prepare a folder for the download");
        return;
    }
    clean_old(dir);
    char sub[TE_PATH_MAX] = { 0 };
    char file[TE_PATH_MAX] = { 0 };
    (void)str_copy(sub, sizeof sub, dir);
    (void)str_append(sub, sizeof sub, "/");
    for (size_t i = 0; i < sizeof rnd; i++) {
        char hx[3] = { 0 };
        (void)str_fmt(hx, sizeof hx, "%02x", rnd[i]);
        (void)str_append(sub, sizeof sub, hx);
    }
    if (str_fmt(file, sizeof file, "%s/%s", sub, setup_name) != TE_OK ||
        update_download_path(&v, setup_name, path, sizeof path) != TE_OK) {
        finish(u, TE_UPD_FAILED, "Path too long");
        return;
    }
    wchar_t *wsub = te_w_widen(sub);
    wchar_t *wfile = te_w_widen(file);
    if (wsub == nullptr || wfile == nullptr || !CreateDirectoryW(wsub, nullptr)) {
        TE_FREE(wsub);
        TE_FREE(wfile);
        finish(u, TE_UPD_FAILED, "Could not prepare a folder for the download");
        return;
    }
    TE_FREE(wsub);

    sink s = { .max = TE_UPD_SETUP_MAX, .cancel = &u->cancel };
    BCRYPT_ALG_HANDLE alg = nullptr;
    uint8_t got[32] = { 0 };
    rc = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
                 BCRYPT_SUCCESS(BCryptCreateHash(alg, &s.hash, nullptr, 0, nullptr, 0, 0))
             ? TE_OK
             : TE_ERR_SYS;
    if (rc == TE_OK) {
        s.file = CreateFileW(wfile, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        rc = s.file != INVALID_HANDLE_VALUE ? TE_OK : TE_ERR_IO;
    }
    if (rc == TE_OK) {
        rc = https_get(path, &s);
        if (!CloseHandle(s.file) && rc == TE_OK) rc = TE_ERR_IO;
        s.file = INVALID_HANDLE_VALUE;
    }
    if (rc == TE_OK && !BCRYPT_SUCCESS(BCryptFinishHash(s.hash, got, sizeof got, 0))) {
        rc = TE_ERR_SYS;
    }
    if (s.hash != nullptr) BCryptDestroyHash(s.hash);
    if (alg != nullptr) BCryptCloseAlgorithmProvider(alg, 0);
    bool match = rc == TE_OK && memcmp(got, want, sizeof got) == 0;
    if (!match) {
        (void)DeleteFileW(wfile);
        TE_FREE(wfile);
        finish(u, TE_UPD_FAILED, rc != TE_OK ? net_error(rc) : "The download did not match its checksum; it was deleted");
        return;
    }
    AcquireSRWLockExclusive(&u->lock);
    bool fits = wcslen(wfile) < TE_ARRAY_LEN(u->setup);
    if (fits) {
        wcscpy(u->setup, wfile);
        u->have_setup = true;
    }
    ReleaseSRWLockExclusive(&u->lock);
    if (!fits) {
        (void)DeleteFileW(wfile);
    }
    TE_FREE(wfile);
    finish(u, fits ? TE_UPD_READY : TE_UPD_FAILED, fits ? nullptr : "Path too long");
}

static DWORD WINAPI worker(LPVOID arg)
{
    te_updater *u = arg;
    if (u->job == JOB_CHECK) {
        run_check(u);
    } else {
        run_download(u);
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* API */

te_err updater_create(te_updater **out)
{
    *out = nullptr;
    te_updater *u = te_calloc(1, sizeof *u);
    if (u == nullptr) {
        return TE_ERR_NOMEM;
    }
    InitializeSRWLock(&u->lock);
    *out = u;
    return TE_OK;
}

static void join(te_updater *u)
{
    if (u->thread != nullptr) {
        (void)WaitForSingleObject(u->thread, INFINITE);
        CloseHandle(u->thread);
        u->thread = nullptr;
    }
}

void updater_destroy(te_updater **pu)
{
    te_updater *u = *pu;
    if (u == nullptr) {
        return;
    }
    /* A running download stops at its next chunk; a stalled one at the WinHTTP timeouts. */
    InterlockedExchange(&u->cancel, 1);
    join(u);
    TE_FREE(u);
    *pu = nullptr;
}

static bool start(te_updater *u, job_kind job)
{
    AcquireSRWLockExclusive(&u->lock);
    bool busy = u->running;
    if (!busy) {
        u->running = true;
        u->status = TE_UPD_IDLE;
        u->job = job;
    }
    ReleaseSRWLockExclusive(&u->lock);
    if (busy) {
        return false;
    }
    join(u);   /* the previous job's thread has finished: reap it */
    u->thread = CreateThread(nullptr, 0, worker, u, 0, nullptr);
    if (u->thread == nullptr) {
        finish(u, TE_UPD_IDLE, nullptr);
        return false;
    }
    return true;
}

bool updater_start_check(te_updater *u)
{
    return u != nullptr && start(u, JOB_CHECK);
}

bool updater_start_download(te_updater *u, const te_version *v)
{
    if (u == nullptr || v == nullptr) {
        return false;
    }
    AcquireSRWLockExclusive(&u->lock);
    bool busy = u->running;
    if (!busy) {
        u->version = *v;
        u->have_setup = false;
    }
    ReleaseSRWLockExclusive(&u->lock);
    return !busy && start(u, JOB_DOWNLOAD);
}

te_upd_status updater_poll(te_updater *u, te_version *version, char *message, size_t msgsz)
{
    if (msgsz > 0) message[0] = '\0';
    if (u == nullptr) {
        return TE_UPD_IDLE;
    }
    AcquireSRWLockExclusive(&u->lock);
    te_upd_status st = u->running ? TE_UPD_BUSY : u->status;
    if (!u->running) {
        if (version != nullptr) *version = u->version;
        (void)str_copy(message, msgsz, u->message);
        u->status = TE_UPD_IDLE;   /* reported once */
    }
    ReleaseSRWLockExclusive(&u->lock);
    return st;
}

/* The directory this executable is in, as a wide string without a trailing slash. */
static bool exe_dir(wchar_t *out, size_t cap)
{
    DWORD n = GetModuleFileNameW(nullptr, out, (DWORD)cap);
    if (n == 0 || n >= cap) {
        return false;
    }
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash == nullptr) {
        return false;
    }
    *slash = L'\0';
    return true;
}

static bool same_dir(const wchar_t *a, const wchar_t *b)
{
    wchar_t x[MAX_PATH * 2] = { 0 };
    wchar_t y[MAX_PATH * 2] = { 0 };
    if (wcslen(a) >= TE_ARRAY_LEN(x) || wcslen(b) >= TE_ARRAY_LEN(y)) {
        return false;
    }
    wcscpy(x, a);
    wcscpy(y, b);
    for (wchar_t *p = x; *p != L'\0'; p++) if (*p == L'/') *p = L'\\';
    for (wchar_t *p = y; *p != L'\0'; p++) if (*p == L'/') *p = L'\\';
    size_t lx = wcslen(x);
    size_t ly = wcslen(y);
    while (lx > 0 && x[lx - 1] == L'\\') x[--lx] = L'\0';
    while (ly > 0 && y[ly - 1] == L'\\') y[--ly] = L'\0';
    return lx > 0 && _wcsicmp(x, y) == 0;
}

static bool install_location(HKEY root, REGSAM view, const wchar_t *dir)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, UNINSTALL_KEY, 0, KEY_QUERY_VALUE | view, &k) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t loc[MAX_PATH * 2] = { 0 };
    DWORD type = 0;
    DWORD size = sizeof loc - sizeof(wchar_t);
    bool ok = RegQueryValueExW(k, L"InstallLocation", nullptr, &type, (LPBYTE)loc, &size) == ERROR_SUCCESS &&
              (type == REG_SZ || type == REG_EXPAND_SZ) && same_dir(loc, dir);
    RegCloseKey(k);
    return ok;
}

bool updater_installed(bool *all_users)
{
    *all_users = false;
    wchar_t dir[MAX_PATH * 2] = { 0 };
    if (!exe_dir(dir, TE_ARRAY_LEN(dir))) {
        return false;
    }
    if (install_location(HKEY_CURRENT_USER, 0, dir)) {
        return true;
    }
    if (install_location(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, dir)) {
        *all_users = true;
        return true;
    }
    return false;
}

te_err updater_install(te_updater *u)
{
    if (u == nullptr) {
        return TE_ERR_INVAL;
    }
    bool all = false;
    if (!updater_installed(&all)) {
        return TE_ERR_NOTFOUND;
    }
    wchar_t setup[MAX_PATH * 2] = { 0 };
    AcquireSRWLockShared(&u->lock);
    bool have = u->have_setup && !u->running;
    if (have) wcscpy(setup, u->setup);
    ReleaseSRWLockShared(&u->lock);
    if (!have) {
        return TE_ERR_NOTFOUND;
    }
    /* Fixed arguments only: the path is ours, quoted; nothing comes from the server. */
    wchar_t cmd[MAX_PATH * 2 + 128] = { 0 };
    int n = _snwprintf(cmd, TE_ARRAY_LEN(cmd) - 1, L"\"%ls\" /SILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS /relaunch=1 %ls",
                       setup, all ? L"/ALLUSERS" : L"/CURRENTUSER");
    if (n < 0) {
        return TE_ERR_TRUNC;
    }
    wchar_t cwd[MAX_PATH * 2] = { 0 };
    wcscpy(cwd, setup);
    wchar_t *slash = wcsrchr(cwd, L'\\');
    if (slash == nullptr) slash = wcsrchr(cwd, L'/');
    if (slash != nullptr) *slash = L'\0';
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi = { 0 };
    if (!CreateProcessW(setup, cmd, nullptr, nullptr, FALSE, 0, nullptr, cwd, &si, &pi)) {
        LOG_W("update: could not start the installer (error %lu)", (unsigned long)GetLastError());
        return TE_ERR_SYS;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TE_OK;
}
