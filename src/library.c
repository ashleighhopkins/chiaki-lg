#include "library_private.h"
#include "qrcodegen.h"
#include <arpa/inet.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <inttypes.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <chiaki/discovery.h>
#include "art.h"

bool pause_worker(Worker *w, int ms)
{
    while (ms > 0 && !stopped(w)) {
        SDL_Delay(SDL_min(40, ms));
        ms -= 40;
    }
    return !stopped(w);
}
void report(Worker *w, const char *msg, const char *code)
{
    SDL_LockMutex(w->lock);
    COPY(w->message, msg);
    COPY(w->code, code);
    SDL_UnlockMutex(w->lock);
}

static json_object *read_json(Response *res)
{
    json_object *j = res->data ? json_tokener_parse(res->data) : NULL;
    discard(res);
    return j;
}

static void discover(Worker *w)
{
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(w->ps5 ? CHIAKI_DISCOVERY_PORT_PS5 : CHIAKI_DISCOVERY_PORT_PS4)};
    if (inet_pton(AF_INET, w->host, &addr.sin_addr) != 1)
        return;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return;
    char buf[2048], name[128] = "";
    const char *state = "Unreachable";
    int len = snprintf(buf, sizeof(buf), "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:%s\n",
                       w->ps5 ? CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS5
                              : CHIAKI_DISCOVERY_PROTOCOL_VERSION_PS4);
    if (!connect(fd, (struct sockaddr *)&addr, sizeof(addr)) && send(fd, buf, len, 0) > 0) {
        for (int i = 0; i < 32 && pause_worker(w, 40); i++) {
            ssize_t n = recv(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
            if (n <= 0)
                continue;
            buf[n] = 0;
            if (!strncmp(buf, "HTTP/1.1 200", 12))
                state = "Ready";
            else if (!strncmp(buf, "HTTP/1.1 620", 12))
                state = "Standby";
            else
                continue;
            char *p = strstr(buf, "\nhost-name:");
            if (p) {
                p += 11;
                while (*p == ' ')
                    p++;
                p[strcspn(p, "\r\n")] = 0;
                COPY(name, p);
            }
            break;
        }
    }
    close(fd);
    SDL_LockMutex(w->lock);
    COPY(w->state, state);
    COPY(w->name, name);
    SDL_UnlockMutex(w->lock);
}

static bool artwork_url(const char *url)
{
    const char *sites[] = {"image.api.playstation.com",
                           "image.api.np.km.playstation.net",
                           "apollo2.dl.playstation.net",
                           "gs2-sec.ww.prod.dl.playstation.net",
                           "psnobj.prod.dl.playstation.net",
                           "vulcan.dl.playstation.net",
                           "static-resource.np.community.playstation.net"};
    if (strncmp(url, "https://", 8) || strpbrk(url, "\\\r\n\t "))
        return false;
    for (size_t i = 0; i < SDL_arraysize(sites); i++) {
        size_t n = strlen(sites[i]);
        if (!strncmp(url + 8, sites[i], n) && url[8 + n] == '/')
            return true;
    }
    return false;
}
static void save_art(const char *path, const unsigned char hash[32], const Response *res)
{
    char tmp[1150];
    snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
    int out = mkstemp(tmp);
    if (out < 0)
        return;
    bool ok = write(out, hash, 32) == 32 && write(out, res->data, res->size) == (ssize_t)res->size;
    if (close(out) || !ok || rename(tmp, path))
        unlink(tmp);
}

static SDL_Surface *fetch_art(Worker *w, int slot, const char *url, ArtworkKind kind)
{
    int limit = kind == COVER ? 2097152 : 4194304;
    if (!artwork_url(url))
        return NULL;
    unsigned char hash[32], actual[32];
    SHA256((const unsigned char *)url, strlen(url), hash);
    char path[1100];
    snprintf(path, sizeof(path), "%s.cover%d", w->path, slot);
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd >= 0) {
        struct stat st;
        SDL_Surface *s = NULL;
        if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 32 && st.st_size <= limit + 32 &&
            read(fd, actual, 32) == 32 && !memcmp(hash, actual, 32)) {
            int len = st.st_size - 32;
            unsigned char *data = malloc(len);
            if (data && read(fd, data, len) == len)
                s = art_decode(data, len, kind);
            free(data);
        }
        close(fd);
        if (s)
            return s;
    }
    Response res = library_http(w, url, NULL, NULL);
    SDL_Surface *s = res.status == 200 && res.size <= (size_t)limit
                         ? art_decode((unsigned char *)res.data, res.size, kind)
                         : NULL;
    if (s)
        save_art(path, hash, &res);
    discard(&res);
    return s;
}

static size_t count(json_object *a)
{
    return json_object_is_type(a, json_type_array) ? json_object_array_length(a) : 0;
}
static json_object *get(Worker *w, const char *url, const char *body)
{
    Response res = library_http(w, url, body, w->access);
    if (res.status == 401 && body == NULL && !stopped(w) && !w->command_deadline) {
        discard(&res);
        if (!w->refresh[0] && !w->session[0]) {
            w->rejected = true;
            return NULL;
        }
        if (!renew(w))
            return NULL;
        res = library_http(w, url, NULL, w->access);
    }
    w->delay_ms = res.delay_ms ? res.delay_ms : 1500;
    if (res.status == 401 && !w->command_deadline && !body)
        w->rejected = true;
    if (res.status < 200 || res.status >= 300) {
        discard(&res);
        return NULL;
    }
    return read_json(&res);
}
static int newest(const void *a, const void *b)
{
    return strcmp(((const Game *)b)->date, ((const Game *)a)->date);
}
static bool collect(Worker *w, json_object *clients, json_object *history)
{
    json_object *devices = json_object_object_get(clients, "clients"), *device = NULL;
    int matches = 0;
    for (size_t i = 0; i < count(devices); i++) {
        json_object *v = json_object_array_get_idx(devices, i);
        if (strcmp(field(v, "platform"), "PS5"))
            continue;
        const char *name = field(json_object_object_get(v, "device"), "name");
        if (!w->name[0] || strcasecmp(w->name, name))
            continue;
        device = v;
        matches++;
    }
    if (matches != 1)
        return false;
    COPY(w->duid, field(device, "duid"));
    json_object *data = json_object_object_get(device, "systemData");
    json_object *installed =
        json_object_object_get(json_object_object_get(data, "installedTitles"), "titles");
    json_object *played = json_object_object_get(history, "titles");
    if (!count(installed) || !count(played))
        return false;
    Game rows[50] = {0};
    int used = 0;
    for (size_t i = 0; i < count(played) && used < 50; i++) {
        json_object *v = json_object_array_get_idx(played, i);
        const char *id = field(v, "titleId"), *category = field(v, "category");
        if (!*id || strlen(id) > 90 || strstr(category, "_app"))
            continue;
        for (size_t j = 0; j < count(installed); j++) {
            json_object *t = json_object_array_get_idx(installed, j);
            if (strcasecmp(id, field(t, "npTitleId")))
                continue;
            Game *g = rows + used;
            const char *date = field(t, "lastAccessDateTime");
            if (!*date)
                date = field(v, "lastPlayedDateTime");
            if (!*date)
                break;
            json_object *concept = json_object_object_get(t, "conceptId");
            const char *cid = json_object_get_string(concept);
            if (cid && strlen(cid) < sizeof(g->concept_id))
                COPY(g->concept_id, cid);
            COPY(g->date, date);
            COPY(g->id, id);
            size_t len = strlen(id);
            if (len > 3 && !strcmp(id + len - 3, "_00"))
                g->id[len - 3] = 0;
            COPY(g->title, field(v, "localizedName"));
            if (!g->title[0])
                COPY(g->title, field(v, "name"));
            COPY(g->url, field(v, "localizedImageUrl"));
            if (!g->url[0])
                COPY(g->url, field(v, "imageUrl"));
            if (g->title[0])
                used++;
            break;
        }
    }
    qsort(rows, used, sizeof(Game), newest);
    SDL_LockMutex(w->lock);
    w->count = SDL_min(used, GAME_LIMIT);
    memcpy(w->games, rows, sizeof(Game) * w->count);
    SDL_UnlockMutex(w->lock);
    return true;
}

static bool launch(Worker *w)
{
    if (w->action < 0 || w->action >= w->count || !w->duid[0])
        return false;
    json_object *params = json_object_new_object(), *ids = json_object_new_array(),
                *detail = json_object_new_object(), *body = json_object_new_object();
    json_object_array_add(ids, json_object_new_string(w->games[w->action].id));
    json_object_object_add(params, "titleIds", ids);
    json_object_object_add(detail, "parameters", params);
    json_object_object_add(detail, "platform", json_object_new_string("PS5"));
    json_object_object_add(detail, "duid", json_object_new_string(w->duid));
    json_object_object_add(detail, "commandType", json_object_new_string("launchTitle"));
    json_object_object_add(body, "commandDetail", detail);
    json_object *result = get(w, NAV "commands", json_object_to_json_string(body));
    json_object_put(body);
    char url[1024];
    const char *id = field(result, "commandId");
    char *escaped = *id && strlen(id) < 200 ? curl_easy_escape(NULL, id, 0) : NULL;
    json_object_put(result);
    if (!escaped)
        return false;
    snprintf(url, sizeof(url),
             NAV "commands?platform=PS5&commandIds=%s&includeFields=actions,commandDetail&"
                 "commandStatus=executing,completed",
             escaped);
    curl_free(escaped);
    w->command_deadline = SDL_GetTicks() + 10000;
    while (!stopped(w) && (Sint32)(w->command_deadline - SDL_GetTicks()) > 0) {
        json_object *answer = get(w, url, NULL);
        if (!answer)
            break;
        json_object *items = json_object_object_get(answer, "commands");
        json_object *cmd = count(items) ? json_object_array_get_idx(items, 0)
                                        : json_object_object_get(answer, "command");
        const char *status = field(cmd ? cmd : answer, "commandStatus");
        bool done = !strcasecmp(status, "completed"), failed = !strcasecmp(status, "failed");
        json_object_put(answer);
        if (done || failed)
            return done && !stopped(w);
        int left = (Sint32)(w->command_deadline - SDL_GetTicks());
        if (left <= 0 || !pause_worker(w, SDL_min(left, w->delay_ms)))
            break;
    }
    return false;
}

static const char *media_url(json_object *list, const char *role)
{
    for (size_t i = 0; i < count(list); i++) {
        json_object *item = json_object_array_get_idx(list, i);
        if (!strcmp(field(item, "type"), "IMAGE") && !strcmp(field(item, "role"), role) &&
            artwork_url(field(item, "url")))
            return field(item, "url");
    }
    return "";
}

static SDL_Surface *banner(Worker *w, const char *concept_id, bool *with_logo)
{
    if (!concept_id[0] || strlen(concept_id) > 24 ||
        strspn(concept_id, "0123456789") != strlen(concept_id))
        return NULL;
    // chiaki-ng-core public_web/queries/conceptRetrieveForMedia.gql
    static const char query[] =
        "https://web.np.playstation.com/api/graphql/v1/"
        "op?operationName=conceptRetrieveForMedia&variables=%7B%22conceptId%22%3A%22";
    static const char extensions[] =
        "%22%7D&extensions=%7B%22persistedQuery%22%3A%7B%22version%22%3A1%2C%22sha256Hash%22%3A%"
        "22615a2c4618229aa2f11c10fe497eaf4fdc151e4dcc0b6b82e154aeacb0123c2d%22%7D%7D";
    char url[512];
    snprintf(url, sizeof(url), "%s%s%s", query, concept_id, extensions);
    Response res = library_http(w, url, NULL, NULL);
    if (res.status != 200) {
        discard(&res);
        return NULL;
    }
    json_object *doc = read_json(&res);
    json_object *concept =
        json_object_object_get(json_object_object_get(doc, "data"), "conceptRetrieve");
    if (strcmp(field(concept, "id"), concept_id)) {
        json_object_put(doc);
        return NULL;
    }
    json_object *media = json_object_object_get(concept, "media");
    json_object *product =
        json_object_object_get(json_object_object_get(concept, "defaultProduct"), "media");
    const char *bg = media_url(media, "BACKGROUND_LAYER_ART");
    const char *hero = media_url(media, "HERO_CHARACTER");
    const char *logo = media_url(media, "LOGO");
    if (!*logo)
        logo = media_url(product, "LOGO");
    if (!*bg)
        bg = media_url(media, "MASTER");
    SDL_Surface *s = fetch_art(w, GAME_LIMIT, bg, BACKDROP);
    if (s && !stopped(w)) {
        SDL_Surface *fg = fetch_art(w, GAME_LIMIT + 1, hero, FIGURE);
        SDL_Surface *brand = fetch_art(w, GAME_LIMIT + 2, logo, LOGO);
        *with_logo = brand != NULL;
        art_banner(s, fg, brand);
        SDL_FreeSurface(fg);
        SDL_FreeSurface(brand);
    }
    json_object_put(doc);
    return s;
}

static const char *portrait_url(json_object *details)
{
    json_object *avatars = json_object_object_get(details, "avatars");
    const char *sizes[] = {"l", "m", "xl", "s"};
    for (size_t n = 0; n < SDL_arraysize(sizes); n++) {
        for (size_t i = 0; i < count(avatars); i++) {
            json_object *avatar = json_object_array_get_idx(avatars, i);
            if (!strcmp(field(avatar, "size"), sizes[n]))
                return field(avatar, "url");
        }
    }
    return "";
}

static json_object *account_info(Worker *w, const char *account, const char *access)
{
    if (!*access || strlen(account) != 12 || account[11] != '=' || account[10] == '=')
        return NULL;
    unsigned char raw[12];
    if (EVP_DecodeBlock(raw, (const unsigned char *)account, 12) != 9)
        return NULL;
    uint64_t id = 0;
    for (int i = 7; i >= 0; i--)
        id = (id << 8) | raw[i];
    if (!id)
        return NULL;
    char url[160];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/%" PRIu64 "/profiles", id);
    Response reply = library_http(w, url, NULL, access);
    if (reply.status != 200) {
        discard(&reply);
        return NULL;
    }
    return read_json(&reply);
}

static void portraits(Worker *w)
{
    json_object *root = json_object_from_file(w->path);
    json_object *list = json_object_object_get(root, "profiles");
    int index = 0;
    for (size_t pos = 0; pos <= count(list) && index < AVATAR_LIMIT && !stopped(w); pos++) {
        json_object *entry = pos ? json_object_array_get_idx(list, pos - 1) : root;
        if (!json_object_is_type(entry, json_type_object))
            continue;
        int slot = index++;
        const char *account = field(entry, "psn_account_id");
        bool active = *account && !strcmp(w->account, account);
        const char *access = active ? w->access : field(entry, "library_access");
        if (!active &&
            json_object_get_int64(json_object_object_get(entry, "library_until")) <= time(NULL))
            access = "";
        if (!*account)
            continue;
        char cache[1100];
        snprintf(cache, sizeof(cache), "%s.avatar%d", w->path, slot);
        unsigned char key[32], found[32];
        SHA256((const unsigned char *)account, strlen(account), key);
        SDL_Surface *s = NULL;
        bool fresh = false;
        int fd = open(cache, O_RDONLY | O_NOFOLLOW);
        if (fd >= 0) {
            struct stat st;
            if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 32 && st.st_size <= 524320 &&
                read(fd, found, 32) == 32 && !memcmp(found, key, 32)) {
                int size = st.st_size - 32;
                unsigned char *bytes = malloc(size);
                if (bytes && read(fd, bytes, size) == size)
                    s = art_decode(bytes, size, AVATAR);
                fresh = s && difftime(time(NULL), st.st_mtime) < 86400;
                free(bytes);
            }
            close(fd);
        }
        if (*access && (!fresh || (active && w->needs_name))) {
            json_object *details = account_info(w, account, access);
            const char *name = field(details, "onlineId");
            if (active && w->needs_name && *name && strlen(name) < sizeof(w->online_id) &&
                !strpbrk(name, "\r\n"))
                COPY(w->online_id, name);
            const char *raw = portrait_url(details);
            char url[1024];
            int len = snprintf(url, sizeof(url), "%s%s", !strncmp(raw, "http://", 7) ? "https://" : "",
                               !strncmp(raw, "http://", 7) ? raw + 7 : raw);
            if (!fresh && len > 0 && len < (int)sizeof(url) && artwork_url(url)) {
                Response reply = library_http(w, url, NULL, NULL);
                SDL_Surface *updated = reply.status == 200 && reply.size <= 524288
                                           ? art_decode((unsigned char *)reply.data, reply.size, AVATAR)
                                           : NULL;
                if (updated) {
                    SDL_FreeSurface(s);
                    s = updated;
                    save_art(cache, key, &reply);
                }
                discard(&reply);
            }
            json_object_put(details);
        }
        if (s) {
            SDL_LockMutex(w->lock);
            SDL_FreeSurface(w->portraits[slot]);
            w->portraits[slot] = s;
            SDL_UnlockMutex(w->lock);
        }
    }
    json_object_put(root);
}

static int run(void *p)
{
    Worker *w = p;
    if (w->action == -2)
        discover(w);
    if (stopped(w) || !w->ps5)
        goto done;
    if (!sign_in_available() && w->action == -2)
        goto done;
    if (w->action == -4) {
        sign_in(w);
        goto done;
    }
    if (!w->session[0] && !w->refresh[0] && !w->access[0]) {
        if (w->action == -2)
            portraits(w);
        if (w->action != -1)
            goto done;
        sign_in(w);
        goto done;
    }
    if (!w->access[0] || (Sint32)(w->expires - SDL_GetTicks()) <= 0) {
        if (!w->refresh[0] && !w->session[0]) {
            w->rejected = true;
            goto done;
        }
        if (!renew(w)) {
            report(w, "PSN unavailable. You can still play locally.", "");
            goto done;
        }
    }
    if (w->action >= 0) {
        w->connect = launch(w);
        w->command_deadline = 0;
        if (!w->connect)
            report(w, "Start not confirmed. Check your console or use Play.", "");
        goto done;
    }
    if (w->action == -2 || w->action == -3)
        portraits(w);
    if (!w->name[0] && w->action != -2)
        discover(w);
    if (!w->name[0]) {
        report(w, "Console unavailable. Use Play to connect locally.", "");
        goto done;
    }
    report(w, "Loading recently played games…", "");
    json_object *devices =
        get(w, NAV "clients?platform=PS5&includeFields=device,systemData&limit=10&offset=0", NULL);
    json_object *history =
        devices
            ? get(w, "https://m.np.playstation.com/api/gamelist/v2/users/me/titles?limit=50&offset=0",
                  NULL)
            : NULL;
    bool ok = history && collect(w, devices, history);
    json_object_put(devices);
    json_object_put(history);
    if (!ok) {
        report(w, "No matching library available. Local play is still available.", "");
        goto done;
    }
    report(w, w->count ? "" : "No recent games found on this console.", "");
    SDL_AtomicSet(&w->downloading, 1);
    for (int i = 0; i < w->count && !stopped(w); i++) {
        SDL_Surface *s = fetch_art(w, i, w->games[i].url, COVER);
        SDL_LockMutex(w->lock);
        SDL_FreeSurface(w->art[i]);
        w->art[i] = s;
        SDL_UnlockMutex(w->lock);
        if (i == 0 && !stopped(w)) {
            bool with_logo = false;
            SDL_Surface *bg = banner(w, w->games[0].concept_id, &with_logo);
            if (bg && !stopped(w)) {
                SDL_LockMutex(w->lock);
                SDL_FreeSurface(w->banner);
                w->banner = bg;
                w->with_logo = with_logo;
                SDL_UnlockMutex(w->lock);
            } else
                SDL_FreeSurface(bg);
        }
    }
done:
    SDL_AtomicSet(&w->finished, 1);
    return 0;
}

static json_object *profile(json_object *root, const char *account)
{
    if (!account || !*account)
        return NULL;
    if (!strcmp(field(root, "psn_account_id"), account))
        return root;
    json_object *list = json_object_object_get(root, "profiles");
    for (size_t i = 0; i < count(list); i++) {
        json_object *obj = json_object_array_get_idx(list, i);
        if (!strcmp(field(obj, "psn_account_id"), account))
            return obj;
    }
    return NULL;
}
static bool store(Worker *w)
{
    if (!w->changed && !w->rejected && !(w->needs_name && w->online_id[0]))
        return true;
    json_object *root = json_object_from_file(w->path);
    json_object *entry = profile(root, w->account);
    if (entry && w->needs_name && w->online_id[0] && !w->rejected && !*field(entry, "name"))
        json_object_object_add(entry, "name", json_object_new_string(w->online_id));
    if (entry && (w->changed || w->rejected)) {
        json_object_object_del(entry, "psn_session_v1");
        json_object_object_del(entry, "library_access");
        json_object_object_del(entry, "library_until");
        json_object_object_del(entry, "library_token");
        if (!w->rejected) {
            if (w->session[0]) {
                if (!seal_session(w, entry)) {
                    json_object_put(root);
                    return false;
                }
            } else if (w->refresh[0])
                json_object_object_add(entry, "library_token", json_object_new_string(w->refresh));
            else if (w->access[0]) {
                int seconds = (Sint32)(w->expires - SDL_GetTicks()) / 1000;
                if (seconds > 0) {
                    json_object_object_add(entry, "library_access", json_object_new_string(w->access));
                    json_object_object_add(entry, "library_until",
                                           json_object_new_int64((int64_t)time(NULL) + seconds));
                }
            }
            if (w->remote[0])
                json_object_object_add(entry, "psn_refresh_token", json_object_new_string(w->remote));
        }
    }
    bool saved = entry && !config_save(w->path, root);
    json_object_put(root);
    if (saved)
        w->changed = false;
    return saved;
}
void library_request(Library *l, int game)
{
    Worker *w = l->worker;
    if (!w)
        return;
    if (w->thread && game >= 0 && SDL_AtomicGet(&w->downloading)) {
        if (game >= l->count || game >= w->count || strcmp(l->games[game].id, w->games[game].id))
            return;
        SDL_AtomicSet(&w->stop, 1);
        SDL_WaitThread(w->thread, NULL);
        w->thread = NULL;
        SDL_AtomicSet(&w->stop, 0);
    }
    if (w->thread)
        return;
    SDL_AtomicSet(&w->downloading, 0);
    if (l->unavailable && game != -2) {
        COPY(l->message, "QR sign-in unavailable in this build. Use local Play.");
        return;
    }
    if (game == -1 && w->last_fetch && SDL_GetTicks() - w->last_fetch < 30000) {
        COPY(l->message, "Please wait before trying again.");
        return;
    }
    if (game == -1 || game == -4 || w->refresh[0])
        w->last_fetch = SDL_GetTicks();
    w->action = game;
    SDL_AtomicSet(&w->finished, 0);
    w->connect = false;
    report(w,
           game >= 0                    ? "Asking your PS5 to start the game…"
           : (game == -1 || game == -4) ? "Preparing…"
                                        : "",
           "");
    w->thread = SDL_CreateThread(run, "library", w);
    l->working = w->thread != NULL;
    l->loading_covers = false;
    if (!l->working)
        COPY(l->message, "Could not start the library.");
}
void library_open(Library *l, const AppConfig *cfg, const char *path)
{
    Worker *w = calloc(1, sizeof(*w));
    if (!w)
        return;
    w->lock = SDL_CreateMutex();
    if (!w->lock) {
        free(w);
        return;
    }
    l->worker = w;
    l->unavailable = !sign_in_available();
    COPY(w->path, path);
    COPY(w->host, cfg->host ? cfg->host : "");
    COPY(w->account, cfg->psn_account_id_b64 ? cfg->psn_account_id_b64 : "");
    COPY(w->state, *w->host ? "Checking…" : "Setup needed");
    w->ps5 = cfg->ps5;
    json_object *root = json_object_from_file(path);
    json_object *entry = profile(root, w->account);
    w->needs_name = entry && !*field(entry, "name");
    if (*field(entry, "psn_session_v1")) {
        if (!restore_session(w, entry))
            COPY(l->message, "Could not open saved session. Sign in again.");
    } else
        COPY(w->refresh, field(entry, "library_token"));
    if (!w->session[0] && !w->refresh[0] && *field(entry, "library_access")) {
        COPY(w->access, field(entry, "library_access"));
        int64_t until = json_object_get_int64(json_object_object_get(entry, "library_until"));
        int64_t now = time(NULL);
        w->expires = SDL_GetTicks() + (until > now && until <= now + 86400 ? (until - now) * 1000 : 0);
    }
    json_object_put(root);
    l->persistent = w->session[0] != 0;
    l->signed_in = !l->unavailable && (l->persistent || w->refresh[0] || w->access[0]);
    library_request(l, -2);
}
static void clear_games(Library *l)
{
    if (l->banner)
        SDL_DestroyTexture(l->banner);
    l->banner = NULL;
    l->with_logo = false;
    for (int i = 0; i < GAME_LIMIT; i++)
        if (l->games[i].cover)
            SDL_DestroyTexture(l->games[i].cover);
    memset(l->games, 0, sizeof(l->games));
    l->count = 0;
}
void library_close(Library *l)
{
    Worker *w = l->worker;
    if (w) {
        SDL_AtomicSet(&w->stop, 1);
        if (w->thread)
            SDL_WaitThread(w->thread, NULL);
        if ((w->action != -1 && w->action != -4) || !w->remote[0])
            store(w);
        for (int i = 0; i < GAME_LIMIT; i++)
            SDL_FreeSurface(w->art[i]);
        SDL_FreeSurface(w->banner);
        for (int i = 0; i < AVATAR_LIMIT; i++)
            SDL_FreeSurface(w->portraits[i]);
        SDL_DestroyMutex(w->lock);
        OPENSSL_cleanse(w, sizeof(*w));
        free(w);
    }
    for (int i = 0; i < AVATAR_LIMIT; i++)
        if (l->portraits[i])
            SDL_DestroyTexture(l->portraits[i]);
    if (l->qr)
        SDL_DestroyTexture(l->qr);
    clear_games(l);
    memset(l, 0, sizeof(*l));
}
static SDL_Texture *make_qr(SDL_Renderer *r, const char *code)
{
    uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(20)], qr[sizeof(temp)];
    if (!qrcodegen_encodeText(code, temp, qr, qrcodegen_Ecc_MEDIUM, 1, 20, qrcodegen_Mask_AUTO, true))
        return NULL;
    int n = qrcodegen_getSize(qr), scale = 592 / (n + 8), pad = (592 - n * scale) / 2;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 592, 592, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s)
        return NULL;
    SDL_FillRect(s, NULL, 0xffffffff);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            if (qrcodegen_getModule(qr, x, y))
                SDL_FillRect(s, &(SDL_Rect){pad + x * scale, pad + y * scale, scale, scale},
                             0xff000000);
    SDL_Texture *t = SDL_CreateTextureFromSurface(r, s);
    SDL_FreeSurface(s);
    return t;
}
void library_update(Library *l, SDL_Renderer *r, AppConfig *cfg)
{
    Worker *w = l->worker;
    if (!w || !w->thread)
        return;
    bool finished = SDL_AtomicGet(&w->finished);
    l->loading_covers = SDL_AtomicGet(&w->downloading) != 0;
    SDL_LockMutex(w->lock);
    COPY(l->message, w->message);
    COPY(l->state, w->state);
    COPY(l->console, w->name);
    if (strcmp(l->code, w->code)) {
        COPY(l->code, w->code);
        if (l->qr)
            SDL_DestroyTexture(l->qr);
        l->qr = l->code[0] ? make_qr(r, l->code) : NULL;
    }
    bool changed = w->count != l->count;
    for (int i = 0; i < w->count; i++)
        if (strcmp(w->games[i].id, l->games[i].id) || strcmp(w->games[i].title, l->games[i].title) ||
            strcmp(w->games[i].url, l->games[i].url))
            changed = true;
    if (changed) {
        clear_games(l);
        l->count = w->count;
        memcpy(l->games, w->games, sizeof(l->games));
    }
    for (int i = 0; i < AVATAR_LIMIT; i++)
        if (w->portraits[i]) {
            if (l->portraits[i])
                SDL_DestroyTexture(l->portraits[i]);
            l->portraits[i] = art_texture(r, w->portraits[i]);
            SDL_FreeSurface(w->portraits[i]);
            w->portraits[i] = NULL;
        }
    if (w->banner) {
        if (l->banner)
            SDL_DestroyTexture(l->banner);
        l->banner = art_texture(r, w->banner);
        l->with_logo = w->with_logo;
        SDL_FreeSurface(w->banner);
        w->banner = NULL;
    }
    for (int i = 0; i < w->count; i++)
        if (w->art[i]) {
            if (l->games[i].cover)
                SDL_DestroyTexture(l->games[i].cover);
            l->games[i].cover = art_texture(r, w->art[i]);
            SDL_FreeSurface(w->art[i]);
            w->art[i] = NULL;
        }
    SDL_UnlockMutex(w->lock);
    if (!finished)
        return;
    SDL_WaitThread(w->thread, NULL);
    w->thread = NULL;
    l->working = false;
    l->loading_covers = false;
    bool just_signed_in =
        (w->action == -4 || w->action == -1) && w->remote[0] && w->changed && !w->rejected;
    if (!store(w)) {
        COPY(l->message, "Could not save sign-in securely.");
        if (just_signed_in) {
            OPENSSL_cleanse(w->refresh, sizeof(w->refresh));
            OPENSSL_cleanse(w->access, sizeof(w->access));
            OPENSSL_cleanse(w->remote, sizeof(w->remote));
            OPENSSL_cleanse(w->session, sizeof(w->session));
            OPENSSL_cleanse(w->device, sizeof(w->device));
            w->changed = false;
            return;
        }
    }
    if (w->rejected) {
        clear_games(l);
        w->count = 0;
        OPENSSL_cleanse(w->refresh, sizeof(w->refresh));
        OPENSSL_cleanse(w->access, sizeof(w->access));
        OPENSSL_cleanse(w->remote, sizeof(w->remote));
        OPENSSL_cleanse(w->session, sizeof(w->session));
        OPENSSL_cleanse(w->device, sizeof(w->device));
        w->last_fetch = 0;
        COPY(l->message, "Session expired. Sign in again or play locally.");
    }
    if (w->needs_name && w->online_id[0] && !w->rejected && cfg->profile_count) {
        AppProfile *active = &cfg->profiles[cfg->profile];
        if ((!active->name || !*active->name) && active->psn_account_id_b64 &&
            !strcmp(active->psn_account_id_b64, w->account)) {
            free(active->name);
            active->name = strdup(w->online_id);
        }
        w->needs_name = false;
    }
    if (w->remote[0] && cfg->profile_count) {
        AppProfile *p = &cfg->profiles[cfg->profile];
        free(p->psn_refresh_token);
        p->psn_refresh_token = w->remote[0] ? strdup(w->remote) : NULL;
        config_use_profile(cfg, cfg->profile);
        OPENSSL_cleanse(w->remote, sizeof(w->remote));
    }
    w->rejected = false;
    l->connect = w->connect;
    l->persistent = w->session[0] != 0;
    l->signed_in = !l->unavailable && (l->persistent || w->refresh[0] || w->access[0]);
    if (just_signed_in)
        library_request(l, -3);
}
