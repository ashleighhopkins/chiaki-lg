#pragma once

#include <chiaki/session.h>

/* Borrow the selected profile's refresh token. A supplied DUID (64 hex
 * digits) takes precedence over a name. With neither, require one PS5.
 * replacement receives a rotated refresh credential, if any, even on cancellation.
 * poll runs on the caller thread and returns false to cancel. */
bool internet_prepare(ChiakiConnectInfo *info, const char *refresh, const char *duid,
                      const char *console_name, bool (*poll)(const char *status), const char **error, char **replacement);

/* Only before handoff to chiaki_session_init. Clear info->holepunch_session
 * after handoff, since libchiaki finalizes the session on failure too. */
void internet_discard(ChiakiConnectInfo *info);
