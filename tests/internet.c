#include "internet.h"
#include <SDL2/SDL.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

// Entirely synthetic PSN and Chiaki lifecycle. Link without libchiaki.
static ChiakiHolepunchDeviceInfo devices[2] = {
    {CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5, "Lounge", {1}, true},
    {CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5, "Office", {2}, true}};
static int phase, fail_at, starts, cleanup, selected;
static SDL_atomic_t cancel;
static chiaki_socket_t sock = CHIAKI_INVALID_SOCKET;
static char context;
static ChiakiHolepunchSession const session = (ChiakiHolepunchSession)&context;

char *remote_access(const char *refresh, char **replacement)
{
    assert(!strcmp(refresh, "fixture") && replacement && !*replacement);
    return strdup("synthetic");
}

ChiakiErrorCode chiaki_holepunch_list_devices(const char *access, ChiakiHolepunchConsoleType type,
                                              ChiakiHolepunchDeviceInfo **out, size_t *count,
                                              ChiakiLog *log)
{
    assert(type == CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5 && !log->level_mask);
    assert(!strcmp(access, "synthetic"));
    *out = devices;
    *count = 2;
    return CHIAKI_ERR_SUCCESS;
}

void chiaki_holepunch_free_device_list(ChiakiHolepunchDeviceInfo **list)
{
    assert(*list == devices);
    *list = NULL;
}

ChiakiHolepunchSession chiaki_holepunch_session_init(const char *access, ChiakiLog *log)
{
    assert(!log->level_mask && !strcmp(access, "synthetic"));
    starts++;
    phase = 0;
    return session;
}

static ChiakiErrorCode step(ChiakiHolepunchSession s, int n)
{
    assert(s == session && ++phase == n);
    return n == fail_at ? CHIAKI_ERR_NETWORK : CHIAKI_ERR_SUCCESS;
}

ChiakiErrorCode chiaki_holepunch_session_create(ChiakiHolepunchSession s)
{
    if (fail_at == -1) {
        for (int i = 0; i < 200 && !SDL_AtomicGet(&cancel); i++)
            SDL_Delay(5);
        assert(SDL_AtomicGet(&cancel));
        return CHIAKI_ERR_CANCELED;
    }
    return step(s, 1);
}

ChiakiErrorCode holepunch_session_create_offer(ChiakiHolepunchSession s)
{
    return step(s, 2);
}

ChiakiErrorCode chiaki_holepunch_session_start(ChiakiHolepunchSession s, const uint8_t *uid,
                                               ChiakiHolepunchConsoleType type)
{
    assert(type == CHIAKI_HOLEPUNCH_CONSOLE_TYPE_PS5 && uid[0] == selected);
    return step(s, 3);
}

ChiakiErrorCode chiaki_holepunch_session_punch_hole(ChiakiHolepunchSession s,
                                                    ChiakiHolepunchPortType port)
{
    assert(port == CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL);
    return step(s, 4);
}

chiaki_socket_t *chiaki_get_holepunch_sock(ChiakiHolepunchSession s, ChiakiHolepunchPortType port)
{
    assert(s == session && port == CHIAKI_HOLEPUNCH_PORT_TYPE_CTRL);
    return &sock;
}

void chiaki_holepunch_session_fini(ChiakiHolepunchSession s)
{
    assert(s == session);
    cleanup++;
}

void chiaki_holepunch_main_thread_cancel(ChiakiHolepunchSession s, bool stop)
{
    assert(s == session && !stop);
    SDL_AtomicSet(&cancel, 1);
}

static bool poll_status(const char *status)
{
    assert(status && !strstr(status, "synthetic"));
    return strncmp(status, "Opening", 7) != 0;
}

int main(void)
{
    const char *error = NULL;
    char *replacement = NULL;
    ChiakiConnectInfo info = {.ps5 = true};
    assert(!internet_prepare(&info, NULL, NULL, NULL, NULL, &error, &replacement) && error);
    assert(!internet_prepare(&info, "fixture", NULL, NULL, NULL, &error, &replacement));
    assert(!internet_prepare(&info, "fixture", "malformed", "Office", NULL, &error, &replacement));
    assert(!internet_prepare(&info, "fixture", NULL, "Unknown", NULL, &error, &replacement));
    assert(!starts && !cleanup);
    const char *id = "0200000000000000000000000000000000000000000000000000000000000000";
    selected = 2;
    assert(internet_prepare(&info, "fixture", id, "Lounge", NULL, &error, &replacement));
    assert(info.holepunch_session == session && phase == 4 && !error);
    internet_discard(&info);
    internet_discard(&info);
    assert(cleanup == 1);
    devices[1].remoteplay_enabled = false;
    assert(!internet_prepare(&info, "fixture", id, "Lounge", NULL, &error, &replacement));
    selected = 1;
    assert(internet_prepare(&info, "fixture", NULL, NULL, NULL, &error, &replacement));
    internet_discard(&info);
    devices[1].remoteplay_enabled = true;
    for (fail_at = 1; fail_at <= 4; fail_at++) {
        assert(!internet_prepare(&info, "fixture", NULL, "Lounge", NULL, &error, &replacement));
        assert(error && !info.holepunch_session && phase == fail_at && starts == cleanup);
    }
    fail_at = -1;
    assert(!internet_prepare(&info, "fixture", NULL, "Office", poll_status, &error, &replacement));
    assert(SDL_AtomicGet(&cancel) && !info.holepunch_session && starts == cleanup);
    return 0;
}
