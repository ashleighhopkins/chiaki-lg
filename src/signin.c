// Offline fallback for builds without the optional chiaki-ng-core archive.
#include "library_private.h"

bool sign_in_available(void)
{
    return false;
}

bool sign_in(Worker *w)
{
    (void)w;
    return false;
}

bool renew(Worker *w)
{
    (void)w;
    return false;
}

char *remote_access(const char *refresh, char **replacement)
{
    (void)refresh;
    *replacement = NULL;
    return NULL;
}
