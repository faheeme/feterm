/*
 * The background update worker (Windows only; elsewhere every call reports
 * "not supported"). One job runs at a time on its own thread; the UI polls
 * updater_poll() from the main loop and never blocks on the network.
 */
#ifndef TE_UPDATER_H
#define TE_UPDATER_H

#include <stdbool.h>
#include "common.h"
#include "update/update.h"

typedef enum {
    TE_UPD_IDLE,        /* nothing running, nothing to report */
    TE_UPD_BUSY,        /* a check or download is running */
    TE_UPD_CURRENT,     /* checked: this is the latest version */
    TE_UPD_AVAILABLE,   /* checked: a newer version exists (version) */
    TE_UPD_READY,       /* downloaded and verified: updater_install can run it */
    TE_UPD_FAILED,      /* message says why */
} te_upd_status;

typedef struct te_updater te_updater;

bool updater_supported(void);
[[nodiscard]] te_err updater_create(te_updater **out);
void updater_destroy(te_updater **u);   /* waits for a running job to stop */

/* Start a job; false if one is already running or the platform has none. */
bool updater_start_check(te_updater *u);
bool updater_start_download(te_updater *u, const te_version *v);

/* The result of the last job, once: afterwards the status is IDLE again until the next job. */
te_upd_status updater_poll(te_updater *u, te_version *version, char *message, size_t msgsz);

/* FeTerm was installed with the installer here (not the portable zip); all_users: for everyone. */
bool updater_installed(bool *all_users);

/* Start the verified installer silently. On success the caller quits so it can replace the files. */
[[nodiscard]] te_err updater_install(te_updater *u);

#endif
