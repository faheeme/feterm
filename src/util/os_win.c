#include "util/os.h"

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <io.h>

#include <stdlib.h>
#include <string.h>

#include "util/compat_win.h"
#include "util/mem.h"
#include "util/str.h"

/* Copies a UTF-16 path into out as UTF-8 with '/' separators. */
static te_err put_path(const wchar_t *w, char *out, size_t outsz)
{
    char *u = te_w_narrow(w);
    if (u == nullptr) {
        return errno == ENOMEM ? TE_ERR_NOMEM : TE_ERR_INVAL;
    }
    for (char *c = u; *c != '\0'; c++) {
        if (*c == '\\') {
            *c = '/';
        }
    }
    te_err rc = str_copy(out, outsz, u);
    TE_FREE(u);
    if (rc == TE_OK && !os_path_is_absolute(out)) {
        out[0] = '\0';
        return TE_ERR_NOTFOUND;
    }
    return rc;
}

static te_err env_path(const wchar_t *name, char *out, size_t outsz)
{
    const wchar_t *v = _wgetenv(name);
    if (v == nullptr || v[0] == L'\0') {
        return TE_ERR_NOTFOUND;
    }
    return put_path(v, out, outsz);
}

bool os_path_is_absolute(const char *path)
{
    if (path == nullptr) {
        return false;
    }
    bool drive = ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':' &&
                 (path[2] == '/' || path[2] == '\\');
    bool unc = (path[0] == '/' || path[0] == '\\') && (path[1] == '/' || path[1] == '\\');
    return drive || unc;
}

te_err os_home_dir(char *out, size_t outsz)
{
    return env_path(L"USERPROFILE", out, outsz);
}

te_err os_config_base(char *out, size_t outsz)
{
    return env_path(L"APPDATA", out, outsz);
}

te_err os_local_data_base(char *out, size_t outsz)
{
    return env_path(L"LOCALAPPDATA", out, outsz);
}

te_err os_self_exe(char *out, size_t outsz)
{
    if (out == nullptr || outsz < 2) {
        return TE_ERR_INVAL;
    }
    /* Long paths: grow until the name fits (32767 is the Win32 maximum). */
    for (DWORD cap = MAX_PATH; cap <= 32768u; cap *= 2u) {
        wchar_t *w = te_calloc(cap, sizeof *w);
        if (w == nullptr) {
            return TE_ERR_NOMEM;
        }
        DWORD n = GetModuleFileNameW(nullptr, w, cap);
        if (n == 0) {
            TE_FREE(w);
            return TE_ERR_SYS;
        }
        if (n < cap) {
            te_err rc = put_path(w, out, outsz);
            TE_FREE(w);
            return rc;
        }
        TE_FREE(w);
    }
    return TE_ERR_TRUNC;
}

void os_mark_from_internet(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return;
    }
    /* The Mark-of-the-Web lives in an alternate data stream "<file>:Zone.Identifier".
     * ZoneId=3 is the Internet zone, so SmartScreen and apps warn before running it. */
    char stream[2048] = { 0 };
    if (str_fmt(stream, sizeof stream, "%s:Zone.Identifier", path) != TE_OK) {
        return;
    }
    wchar_t *w = te_w_widen(stream);
    if (w == nullptr) {
        return;
    }
    HANDLE h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    TE_FREE(w);
    if (h == INVALID_HANDLE_VALUE) {
        return;   /* best-effort: e.g. a filesystem without ADS support */
    }
    static const char zone[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
    DWORD written = 0;
    (void)WriteFile(h, zone, (DWORD)(sizeof zone - 1), &written, nullptr);
    CloseHandle(h);
}

/* a + b in a new buffer, or nullptr. */
static wchar_t *wcs_join(const wchar_t *a, size_t alen, const wchar_t *b)
{
    size_t blen = wcslen(b);
    size_t total = 0;
    if (ckd_add(&total, alen, blen) || ckd_add(&total, total, (size_t)1)) {
        return nullptr;
    }
    wchar_t *r = te_calloc(total, sizeof *r);
    if (r != nullptr) {
        memcpy(r, a, alen * sizeof *r);
        memcpy(r + alen, b, blen * sizeof *r);
        r[total - 1] = L'\0';
    }
    return r;
}

/* The real directory entry for w (no wildcards). false if missing. */
static bool find_entry(const wchar_t *w, WIN32_FIND_DATAW *fd)
{
    HANDLE h = FindFirstFileW(w, fd);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    FindClose(h);
    fd->cFileName[MAX_PATH - 1] = L'\0';
    return true;
}

/* A real folder: not a file, and not a junction or link (renaming one of those
 * would not move what it points at). */
static bool plain_dir(const WIN32_FIND_DATAW *fd)
{
    return (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (fd->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

void os_fix_dir_case(const char *path)
{
    if (path == nullptr || path[0] == '\0') {
        return;
    }
    wchar_t *w = te_w_widen(path);
    if (w == nullptr) {
        return;
    }
    for (wchar_t *c = w; *c != L'\0'; c++) {
        if (*c == L'/') {
            *c = L'\\';
        }
    }
    const wchar_t *leaf = wcsrchr(w, L'\\');
    leaf = leaf != nullptr ? leaf + 1 : w;
    size_t parent = (size_t)(leaf - w);
    wchar_t *tmp = nullptr;
    wchar_t *from = nullptr;
    WIN32_FIND_DATAW fd = { 0 };

    /* FindFirstFileW treats * and ? as wildcards: only look up a plain name. */
    if (leaf[0] == L'\0' || wcspbrk(leaf, L"*?") != nullptr) {
        goto out;
    }
    tmp = wcs_join(w, wcslen(w), L".case-rename");
    if (tmp == nullptr) {
        goto out;
    }
    /* An earlier start stopped between the two renames below: finish it. */
    if (!find_entry(w, &fd) && find_entry(tmp, &fd) && plain_dir(&fd)) {
        (void)MoveFileW(tmp, w);
    }
    if (!find_entry(w, &fd) || !plain_dir(&fd) || wcscmp(fd.cFileName, leaf) == 0 ||
        _wcsicmp(fd.cFileName, leaf) != 0) {
        goto out;   /* missing, not a folder, already right, or (8.3 alias) not the same name */
    }
    /* Rename from the folder's current spelling. NTFS accepts a rename that only
     * changes case; where that is a no-op (Wine), go through a temporary name. */
    from = wcs_join(w, parent, fd.cFileName);
    if (from == nullptr) {
        goto out;
    }
    (void)MoveFileW(from, w);
    if (find_entry(w, &fd) && wcscmp(fd.cFileName, leaf) != 0 && MoveFileW(from, tmp)) {
        (void)MoveFileW(tmp, w);   /* if this fails, the next start finishes it */
    }
out:
    TE_FREE(from);
    TE_FREE(tmp);
    TE_FREE(w);
}

uint32_t os_clipboard_serial(void)
{
    return (uint32_t)GetClipboardSequenceNumber();
}

void os_harden_process(void)
{
    /* Drop the current directory from the DLL search order so a planted SDL3.dll,
     * pcre2 or freetype next to our working directory cannot be loaded instead of
     * the real one. Resolve the call at run time: it exists on every supported
     * Windows 10 target, but this keeps the binary tolerant of older SDKs. */
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (k32 != nullptr) {
        typedef BOOL(WINAPI * set_default_dll_dirs_fn)(DWORD);
        FARPROC raw = GetProcAddress(k32, "SetDefaultDllDirectories");
        if (raw != nullptr) {
            set_default_dll_dirs_fn set_dirs = nullptr;
            memcpy(&set_dirs, &raw, sizeof set_dirs);   /* FARPROC -> typed fn without a cast warning */
            (void)set_dirs(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS |
                           LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
        }
    }
    (void)SetDllDirectoryW(L"");   /* also removes the current directory for implicit loads */
    /* Move the current directory to after the system directories for SearchPath(). */
    (void)SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT);
}

static void put_why(char *why, size_t whysz, const char *msg)
{
    if (why != nullptr && whysz > 0) {
        (void)str_copy(why, whysz, msg);
    }
}

/* "DOMAIN\\name" for a SID, or its S-1-... string when it has no name. Never fails. */
static void sid_name(PSID sid, char *out, size_t outsz)
{
    wchar_t name[96] = { 0 };
    wchar_t dom[96] = { 0 };
    DWORD nn = (DWORD)(sizeof name / sizeof *name);
    DWORD dn = (DWORD)(sizeof dom / sizeof *dom);
    SID_NAME_USE use;
    wchar_t full[200] = { 0 };
    const size_t fn = sizeof full / sizeof *full;
    if (LookupAccountSidW(nullptr, sid, name, &nn, dom, &dn, &use) && name[0] != L'\0') {
        if (dom[0] != L'\0') {
            (void)wcscpy_s(full, fn, dom);
            (void)wcscat_s(full, fn, L"\\");
        }
        (void)wcscat_s(full, fn, name);
    } else {
        wchar_t *str = nullptr;
        if (ConvertSidToStringSidW(sid, &str) && str != nullptr) {
            (void)wcscpy_s(full, fn, str);
            LocalFree(str);
        }
    }
    char *u = full[0] != L'\0' ? te_w_narrow(full) : nullptr;
    if (u == nullptr || str_copy(out, outsz, u) != TE_OK) {
        (void)str_copy(out, outsz, "another account");
    }
    TE_FREE(u);
}

/* This process's user SID, copied into a heap buffer (free with TE_FREE). */
static PSID current_user_sid(void)
{
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        return nullptr;
    }
    DWORD need = 0;
    (void)GetTokenInformation(tok, TokenUser, nullptr, 0, &need);
    PSID out = nullptr;
    if (need > 0 && need < 65536) {
        TOKEN_USER *tu = te_calloc(1, need);
        if (tu != nullptr && GetTokenInformation(tok, TokenUser, tu, need, &need) && IsValidSid(tu->User.Sid)) {
            DWORD len = GetLengthSid(tu->User.Sid);
            out = te_calloc(1, len);
            if (out != nullptr && !CopySid(len, out, tu->User.Sid)) {
                TE_FREE(out);
            }
        }
        TE_FREE(tu);
    }
    CloseHandle(tok);
    return out;
}

te_err os_private_file(int fd, char *why, size_t whysz)
{
    HANDLE h = fd >= 0 ? (HANDLE)_get_osfhandle(fd) : INVALID_HANDLE_VALUE;
    if (h == INVALID_HANDLE_VALUE || h == nullptr) {
        put_why(why, whysz, "cannot check it");
        return TE_ERR_IO;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) != 0) {
        put_why(why, whysz, "not a regular file");
        return TE_ERR_PERM;
    }
    PSID me = current_user_sid();
    if (me == nullptr) {
        put_why(why, whysz, "cannot tell who you are");
        return TE_ERR_SYS;
    }
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    te_err rc = TE_OK;
    DWORD r = GetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
                              nullptr, &dacl, nullptr, &sd);
    if (r != ERROR_SUCCESS) {
        put_why(why, whysz, "cannot read its permissions");
        rc = TE_ERR_SYS;
    } else if (owner == nullptr || !IsValidSid(owner) || !EqualSid(owner, me)) {
        put_why(why, whysz, "not owned by you");
        rc = TE_ERR_PERM;
    } else if (dacl == nullptr) {
        put_why(why, whysz, "every account can open it (no ACL)");
        rc = TE_ERR_PERM;
    } else {
        ACL_SIZE_INFORMATION asi = { 0 };
        if (!GetAclInformation(dacl, &asi, sizeof asi, AclSizeInformation)) {
            put_why(why, whysz, "cannot read its permissions");
            rc = TE_ERR_SYS;
        }
        for (DWORD i = 0; rc == TE_OK && i < asi.AceCount; i++) {
            void *ace = nullptr;
            if (!GetAce(dacl, i, &ace) || ace == nullptr) {
                put_why(why, whysz, "cannot read its permissions");
                rc = TE_ERR_SYS;
                break;
            }
            const ACE_HEADER *hdr = ace;
            if ((hdr->AceFlags & INHERIT_ONLY_ACE) != 0) {
                continue;   /* applies to children only, not to this file */
            }
            if (hdr->AceType == ACCESS_DENIED_ACE_TYPE) {
                continue;   /* taking access away is always fine */
            }
            if (hdr->AceType != ACCESS_ALLOWED_ACE_TYPE) {
                put_why(why, whysz, "its ACL has entries " APP_DISPLAY_NAME " cannot check");
                rc = TE_ERR_PERM;
                break;
            }
            ACCESS_ALLOWED_ACE *aa = ace;
            PSID sid = (PSID)&aa->SidStart;
            if (aa->Mask != 0 && !EqualSid(sid, me)) {
                char who[128] = { 0 };
                sid_name(sid, who, sizeof who);
                if (why != nullptr && whysz > 0 &&
                    str_fmt(why, whysz, "%s can open it: see the README", who) != TE_OK) {
                    put_why(why, whysz, "other accounts can open it: see the README");
                }
                rc = TE_ERR_PERM;
            }
        }
    }
    if (sd != nullptr) {
        LocalFree(sd);
    }
    TE_FREE(me);
    return rc;
}

void os_no_core_dumps(void)
{
    /* Windows Error Reporting dumps are opt-in per machine; nothing to do here. */
}

bool os_hostname(char *out, size_t outsz)
{
    if (out == nullptr || outsz == 0) {
        return false;
    }
    wchar_t w[256] = { 0 };
    DWORD n = (DWORD)(sizeof w / sizeof *w);
    if (!GetComputerNameExW(ComputerNameDnsHostname, w, &n)) {
        out[0] = '\0';
        return false;
    }
    char *u = te_w_narrow(w);
    if (u == nullptr) {
        out[0] = '\0';
        return false;
    }
    te_err rc = str_copy(out, outsz, u);
    TE_FREE(u);
    if (rc != TE_OK) {
        out[0] = '\0';
        return false;
    }
    return out[0] != '\0';
}
