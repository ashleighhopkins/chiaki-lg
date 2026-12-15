#pragma once
#include "library.h"
#include <json-c/json.h>
#include <curl/curl.h>
#include <openssl/crypto.h>

#define COPY(dst, src) SDL_strlcpy(dst, src, sizeof(dst))
#define NAV "https://web.np.playstation.com/api/cloudAssistedNavigation/v2/users/me/"
typedef struct {
    char *data;
    size_t size;
    long status;
    int delay_ms;
} Response;
typedef struct {
    SDL_mutex *lock;
    SDL_Thread *thread;
    SDL_atomic_t stop, finished, downloading;
    char online_id[64];
    bool needs_name;
    char account[64], path[1024], host[64], name[128], state[48], duid[256];
    char session[4097], device[49];
    char code[512], message[192], refresh[8193], remote[8193], access[8193];
    bool ps5, changed, rejected, connect;
    int action, count;
    Game games[GAME_LIMIT];
    SDL_Surface *art[GAME_LIMIT], *portraits[AVATAR_LIMIT], *banner;
    bool with_logo;
    Uint32 expires, last_fetch, command_deadline;
    int delay_ms;
    // Keep the sign-in library's existing Worker field offsets intact.
    Game recent[GAME_LIMIT], *catalog;
    int recent_count, installed_count, total, page;
    bool installed, save_duid, adding;
    char filter[64];
} Worker;
static inline const char *field(json_object *o, const char *key)
{
    json_object *v = json_object_object_get(o, key);
    return json_object_is_type(v, json_type_string) ? json_object_get_string(v) : "";
}
static inline int number(json_object *o, const char *key)
{
    return json_object_get_int(json_object_object_get(o, key));
}
static inline bool stopped(Worker *w)
{
    return SDL_AtomicGet(&w->stop) != 0;
}
#ifdef __cplusplus
extern "C" {
#endif
void discard(Response *res);
Response library_http(Worker *w, const char *url, const char *body, const char *bearer);
bool pause_worker(Worker *w, int ms);
void report(Worker *w, const char *msg, const char *code);
bool seal_session(Worker *w, json_object *profile);
bool restore_session(Worker *w, json_object *profile);
bool sign_in_available(void);
bool sign_in(Worker *w);
bool renew(Worker *w);
#ifdef __cplusplus
}
#endif
