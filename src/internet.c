#include "internet.h"

#include <SDL2/SDL.h>
#include <openssl/crypto.h>
#include <stdlib.h>
#include <string.h>

extern char *remote_access(const char *refresh_token, char **replacement);

// Chiaki's verbose trace can contain PSN responses. This log must live
// through the streaming session, including the notification thread.
static ChiakiLog quiet;

typedef struct {
    const char *refresh, *duid, *name;
    char **replacement;
    const char *status, *error;
    ChiakiHolepunchSession session;
    SDL_mutex *lock;
    bool canceled, finished;
} Attempt;

static bool select_console(const ChiakiHolepunchDeviceInfo *devices, size_t count,
                           Attempt *a, uint8_t uid[32])
{
    bool by_id = a->duid && *a->duid;
    bool by_name = !by_id && a->name && *a->name;
    uint8_t expected[32];
    if (by_id) {
        if (strlen(a->duid) != 64) return false;
        for (size_t i = 0; i < sizeof(expected); i++) {
            int hi = OPENSSL_hexchar2int(a->duid[i * 2]);
            int lo = OPENSSL_hexchar2int(a->duid[i * 2 + 1]);
            if (hi < 0 || lo < 0) return false;
            expected[i] = (uint8_t)((hi << 4) | lo);
        }
    }

    bool found = false;
    for (size_t i = 0; i < count; i++) {
        const ChiakiHolepunchDeviceInfo *d = &devices[i];
        if (d->type != CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5 || !d->remoteplay_enabled) continue;
        if (by_id && memcmp(d->device_uid, expected, sizeof(expected))) continue;
        if (by_name && (!memchr(d->device_name, 0, sizeof(d->device_name)) ||
                        strcmp(d->device_name, a->name))) continue;
        if (found) return false;
        memcpy(uid, d->device_uid, sizeof(d->device_uid));
        found = true;
    }
    return found;
}

static bool progress(Attempt *a, const char *status)
{
    SDL_LockMutex(a->lock);
    a->status = status;
    bool canceled = a->canceled;
    SDL_UnlockMutex(a->lock);
    return !canceled;
}

static const char *connect_console(Attempt *a, const char *access)
{
    if (!access || !*access || strpbrk(access, "\r\n"))
        return "Sign in again to use Remote Play over the internet.";
    if (!progress(a, "Finding your PS5")) return "Canceled";
    ChiakiHolepunchDeviceInfo *devices = NULL;
    size_t count = 0;
    ChiakiHolepunchConsoleType type = CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5;
    ChiakiErrorCode rc = chiaki_holepunch_list_devices(access, type, &devices, &count, &quiet);
    uint8_t uid[32];
    bool found = rc == CHIAKI_ERR_SUCCESS && select_console(devices, count, a, uid);
    if (devices) chiaki_holepunch_free_device_list(&devices);
    if (rc != CHIAKI_ERR_SUCCESS) return "Could not retrieve your PS5 list from PlayStation Network.";
    if (!found) return "Could not identify one matching PS5 with Remote Play enabled.";

    ChiakiHolepunchSession session = chiaki_holepunch_session_init(access, &quiet);
    if (!session) return "Could not initialize Remote Play.";
    SDL_LockMutex(a->lock);
    a->session = session;
    SDL_UnlockMutex(a->lock);

    // Use Chiaki's STUN path without configuring UPnP on the user's router.
    if (!progress(a, "Opening PlayStation Network session")) return "Canceled";
    if (chiaki_holepunch_session_create(session) != CHIAKI_ERR_SUCCESS)
        return "Could not open a PlayStation Network session.";
    if (!progress(a, "Preparing internet connection")) return "Canceled";
    if (holepunch_session_create_offer(session) != CHIAKI_ERR_SUCCESS)
        return "Could not prepare Remote Play on this network.";
    if (!progress(a, "Contacting your PS5")) return "Canceled";
    if (chiaki_holepunch_session_start(session, uid, type) != CHIAKI_ERR_SUCCESS)
        return "Your PS5 did not accept Remote Play.";
    if (!progress(a, "Connecting to your PS5")) return "Canceled";
    if (chiaki_holepunch_session_punch_hole(session, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL) != CHIAKI_ERR_SUCCESS)
        return "Could not reach your PS5 over the internet.";
    // chiaki_session_start owns registration and the data connection.
    return NULL;
}

void internet_discard(ChiakiConnectInfo *info)
{
    if (!info->holepunch_session) return;
    // Until handoff there is no ChiakiRudp to release the control socket.
    chiaki_socket_t *sock = chiaki_get_holepunch_sock(info->holepunch_session, CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL);
    if (sock && !CHIAKI_SOCKET_IS_INVALID(*sock)) {
        CHIAKI_SOCKET_CLOSE(*sock);
        *sock = CHIAKI_INVALID_SOCKET;
    }
    chiaki_holepunch_session_fini(info->holepunch_session);
    info->holepunch_session = NULL;
}

static int prepare(void *data)
{
    Attempt *a = data;
    char *access = remote_access(a->refresh, a->replacement);
    const char *error = connect_console(a, access);
    if (access) {
        OPENSSL_cleanse(access, strlen(access));
        free(access);
    }

    SDL_LockMutex(a->lock);
    a->error = error;
    if (error || a->canceled) {
        ChiakiConnectInfo pending = {.holepunch_session = a->session};
        a->session = NULL;
        SDL_UnlockMutex(a->lock);
        internet_discard(&pending);
        SDL_LockMutex(a->lock);
    }
    a->finished = true;
    SDL_UnlockMutex(a->lock);
    return 0;
}

bool internet_prepare(ChiakiConnectInfo *info, const char *refresh, const char *duid,
                      const char *console_name, bool (*poll)(const char *), const char **error, char **replacement)
{
    *replacement = NULL;
    *error = "Internet Remote Play requires a PS5.";
    if (!info->ps5 || info->holepunch_session) return false;
    *error = "Sign in to use internet Remote Play.";
    if (!refresh || !*refresh) return false;

    Attempt a = {.refresh = refresh, .replacement = replacement, .duid = duid, .name = console_name,
                 .status = "Signing in to PlayStation Network", .lock = SDL_CreateMutex()};
    *error = "Could not start internet Remote Play.";
    if (!a.lock) return false;
    SDL_Thread *worker = SDL_CreateThread(prepare, "PSN", &a);
    if (!worker) {
        SDL_DestroyMutex(a.lock);
        return false;
    }

    for (;;) {
        SDL_LockMutex(a.lock);
        bool finished = a.finished;
        const char *status = a.status;
        SDL_UnlockMutex(a.lock);
        if (finished) break;
        if (poll && !poll(a.canceled ? "Canceling Remote Play" : status) && !a.canceled) {
            SDL_LockMutex(a.lock);
            a.canceled = true;
            if (a.session && !a.finished)
                chiaki_holepunch_main_thread_cancel(a.session, false);
            SDL_UnlockMutex(a.lock);
        }
        SDL_Delay(30);
    }
    SDL_WaitThread(worker, NULL);
    SDL_DestroyMutex(a.lock);
    info->holepunch_session = a.session;
    if (a.canceled) internet_discard(info);
    *error = a.canceled ? "Canceled" : a.error;
    return info->holepunch_session != NULL;
}
