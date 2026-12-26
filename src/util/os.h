/*
 * The few facts about the operating system the shared code needs: where home
 * and the config base are, where this program is, and what an absolute path
 * looks like. os_posix.c and os_win.c implement it. On Windows every path is
 * returned with '/' separators (C:/Users/me), which all Win32 calls accept.
 */
#ifndef TE_OS_H
#define TE_OS_H

#include <stdbool.h>
#include <stdint.h>
#include "common.h"

/* "/x" on POSIX; "C:/x", "C:\x" or "//server/share" on Windows. */
[[nodiscard]] bool os_path_is_absolute(const char *path);

/* $HOME (POSIX) or %USERPROFILE% (Windows); TE_ERR_NOTFOUND if unset or relative. */
[[nodiscard]] te_err os_home_dir(char *out, size_t outsz);

/* Base for per-user config: $XDG_CONFIG_HOME or ~/.config (POSIX), %APPDATA% (Windows). */
[[nodiscard]] te_err os_config_base(char *out, size_t outsz);

/* Absolute path of the running executable. */
[[nodiscard]] te_err os_self_exe(char *out, size_t outsz);

/*
 * Process-wide security hardening, called once at startup. On Windows it drops
 * the current directory from the DLL and executable search order, so a file
 * planted beside FEterm's working directory cannot be loaded or run in place of
 * a system one (DLL/exe planting). A no-op on POSIX.
 */
void os_harden_process(void);

/*
 * Is the open file fd private to this user? POSIX: a regular file owned by the
 * user with no group, other, execute or special bits (mode 0600 or 0400).
 * Windows: a regular file owned by the user whose ACL grants nothing to any
 * other account (not SYSTEM or Administrators either). TE_ERR_PERM with a short
 * reason in why (which may be nullptr) otherwise.
 */
[[nodiscard]] te_err os_private_file(int fd, char *why, size_t whysz);

/* Keep secrets out of crash dumps: no core files, and on Linux no ptrace or
 * /proc/<pid>/mem access by other processes of the same user. A no-op on Windows. */
void os_no_core_dumps(void);

/* This machine's host name (short or FQDN) into out. false if unavailable. */
[[nodiscard]] bool os_hostname(char *out, size_t outsz);

/*
 * Tag a file that just arrived from a remote host with the Mark-of-the-Web, so
 * the OS treats it as untrusted (SmartScreen/zone warnings). Writes a
 * Zone.Identifier stream on Windows and the com.apple.quarantine attribute on
 * macOS; a no-op on Linux. Best-effort: failure is ignored, since it only adds
 * a warning and never blocks the download.
 */
void os_mark_from_internet(const char *path);

#ifndef _WIN32
/*
 * Make fd non-blocking. Set a pty master's flag before fork(): on macOS the
 * pty driver can refuse it (ENOTTY) while the child is opening the other end.
 * On macOS an ENOTTY whose flag nonetheless took effect counts as success, as
 * the kernel records O_NONBLOCK before asking the driver and reads honour it.
 */
[[nodiscard]] bool os_set_nonblock(int fd);
#endif

#ifdef _WIN32
/* %LOCALAPPDATA%: per-user data that stays on this machine. */
[[nodiscard]] te_err os_local_data_base(char *out, size_t outsz);

/*
 * If the directory at path exists under a name that differs only in case (an
 * older "feterm" or "FeTerm" where path ends in "FEterm"), rename it to path's exact
 * spelling. Windows names ignore case, so this changes only what Explorer
 * shows. Best-effort: on failure (e.g. a file inside is open) the old spelling
 * stays, and every path still resolves to it.
 */
void os_fix_dir_case(const char *path);

/* The clipboard's change counter: it moves whenever any program sets the
 * clipboard. 0 if this process cannot read it. */
[[nodiscard]] uint32_t os_clipboard_serial(void);
#endif

#endif
