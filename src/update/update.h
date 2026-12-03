/*
 * Update check for the Windows build. The latest release comes from
 * GitLab's API over HTTPS (gitlab.com only); the new installer is
 * downloaded into a private folder, checked against the release's
 * SHA256SUMS, and started with fixed arguments. Nothing a server sends is
 * ever used as a path, a command line or a URL: only a version number that
 * has to look like vN.N.N, which picks fixed file names.
 *
 * The parsing below is portable and unit-tested everywhere; the network,
 * hashing and installer parts live in updater_win.c (updater_posix.c is a
 * stub: Linux and macOS update through their package managers).
 */
#ifndef TE_UPDATE_H
#define TE_UPDATE_H

#include <stdbool.h>
#include <stdint.h>
#include "common.h"

#define TE_UPD_HOST        "gitlab.com"
#define TE_UPD_PROJECT     "faheeme/feterm"
#define TE_UPD_API_PATH    "/api/v4/projects/faheeme%2Ffeterm/releases/permalink/latest"
#define TE_UPD_PAGE_URL    "https://gitlab.com/faheeme/feterm/-/releases"
#define TE_UPD_API_MAX     (64u * 1024u)
#define TE_UPD_SUMS_MAX    (8u * 1024u)
#define TE_UPD_SETUP_MAX   (128u * 1024u * 1024u)
#define TE_UPD_VERSION_MAX 24          /* "65535.65535.65535" fits */
#define TE_UPD_INTERVAL_S  (24 * 3600)

typedef struct te_version {
    uint32_t major, minor, patch;
} te_version;

/* "0.5.9" or "v0.5.9": three numbers 0..65535, nothing else. */
[[nodiscard]] bool update_parse_version(const char *s, te_version *out);
int update_version_cmp(const te_version *a, const te_version *b);
void update_version_str(const te_version *v, char *out, size_t outsz);

/*
 * The top-level "tag_name" string of a GitLab release (JSON, len bytes, not
 * necessarily terminated). Keys inside nested objects and text in other
 * strings are never mistaken for it. False if absent, malformed or not a
 * version.
 */
[[nodiscard]] bool update_tag_from_json(const char *json, size_t len, te_version *out);

/* SHA-256 of file in a sha256sum listing ("<64 hex>  name" or "<64 hex> *name" lines). */
[[nodiscard]] bool update_sum_for(const char *sums, size_t len, const char *file, uint8_t out[32]);

/* Fixed release file names and the server path of a release download. */
[[nodiscard]] te_err update_setup_name(const te_version *v, char *out, size_t outsz);
[[nodiscard]] te_err update_download_path(const te_version *v, const char *file, char *out, size_t outsz);
/* The release page a person can open in a browser. */
[[nodiscard]] te_err update_page_url(const te_version *v, char *out, size_t outsz);

/* What the app remembers between runs (update.ini in the config folder). */
typedef struct te_update_state {
    int64_t last_check;              /* Unix time of the last finished check, 0 never */
    char    skip[TE_UPD_VERSION_MAX];  /* a version the user chose to skip, "" none */
} te_update_state;

void update_state_load(const char *path, te_update_state *st);   /* missing or bad file: zeros */
[[nodiscard]] te_err update_state_save(const char *path, const te_update_state *st);
/* A check is due when the last one is older than the interval (or in the future: clock change). */
bool update_due(const te_update_state *st, int64_t now);

#endif
