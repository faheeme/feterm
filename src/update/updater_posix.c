/* Linux and macOS update through their package managers: no in-app updater. */
#include "update/updater.h"

bool updater_supported(void)
{
    return false;
}

te_err updater_create(te_updater **out)
{
    *out = nullptr;
    return TE_ERR_PLATFORM;
}

void updater_destroy(te_updater **u)
{
    *u = nullptr;
}

bool updater_start_check(te_updater *u)
{
    (void)u;
    return false;
}

bool updater_start_download(te_updater *u, const te_version *v)
{
    (void)u;
    (void)v;
    return false;
}

te_upd_status updater_poll(te_updater *u, te_version *version, char *message, size_t msgsz)
{
    (void)u;
    (void)version;
    if (msgsz > 0) message[0] = '\0';
    return TE_UPD_IDLE;
}

bool updater_installed(bool *all_users)
{
    *all_users = false;
    return false;
}

te_err updater_install(te_updater *u)
{
    (void)u;
    return TE_ERR_PLATFORM;
}
