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
static int alphabetical(const void *a, const void *b)
{
    const Game *left = a, *right = b;
    int order = strcasecmp(left->title, right->title);
    return order ? order : strcmp(left->id, right->id);
}

static bool valid_duid(const char *id)
{
    return strlen(id) == 64 && strspn(id, "0123456789abcdefABCDEF") == 64;
}

static json_object *console_device(Worker *w, json_object *clients)
{
    json_object *devices = json_object_object_get(clients, "clients"), *device = NULL;
    for (size_t i = 0; i < count(devices); i++) {
        json_object *v = json_object_array_get_idx(devices, i);
        const char *name = field(json_object_object_get(v, "device"), "name");
        if (strcmp(field(v, "platform"), "PS5")) continue;
        // Once linked by an unambiguous LAN name, never substitute another
        // console on a name collision, even when that PS5 is unreachable.
        if (w->duid[0]) {
            if (strcasecmp(w->duid, field(v, "duid"))) continue;
        } else if (!w->name[0] || strcasecmp(w->name, name))
            continue;
        if (device) return NULL;
        device = v;
    }
    return device;
}

static json_object *installed_titles(json_object *device)
{
    json_object *data = json_object_object_get(device, "systemData");
    return json_object_object_get(json_object_object_get(data, "installedTitles"), "titles");
}

static void game_details(Game *g, json_object *item)
{
    const char *name = field(item, "localizedName"), *image = field(item, "localizedImageUrl");
    if (!*name) name = field(item, "name");
    if (!*image) image = field(item, "imageUrl");
    if (*name) COPY(g->title, name);
    if (artwork_url(image)) COPY(g->url, image);
}

static bool collect(Worker *w, json_object *clients, json_object *history)
{
    json_object *device = console_device(w, clients);
    json_object *installed = installed_titles(device);
    json_object *played = json_object_object_get(history, "titles");
    if (!device || !json_object_is_type(installed, json_type_array) || w->rejected) return false;
    // One bounded catalogue per profile. Only the visible page owns textures.
    size_t capacity = SDL_min(count(installed), 4096u);
    Game *catalog = calloc(capacity ? capacity : 1, sizeof(Game));
    if (!catalog) return false;
    Game recent[50] = {0};
    int used = 0, recents = 0;
    for (size_t i = 0; i < capacity; i++) {
        json_object *t = json_object_array_get_idx(installed, i);
        const char *id = field(t, "npTitleId");
        size_t len = strlen(id);
        if (!len || len >= sizeof(catalog->id)) continue;
        Game *g = &catalog[used];
        memset(g, 0, sizeof(*g));
        COPY(g->id, id);
        if (len > 3 && !strcmp(id + len - 3, "_00")) g->id[len - 3] = 0;
        bool duplicate = false;
        for (int j = 0; j < used; j++)
            if (!strcasecmp(catalog[j].id, g->id)) duplicate = true;
        if (duplicate) continue;
        const char *cid = json_object_get_string(json_object_object_get(t, "conceptId"));
        if (cid && strlen(cid) < sizeof(g->concept_id) && strspn(cid, "0123456789") == strlen(cid))
            COPY(g->concept_id, cid);
        COPY(g->date, field(t, "lastAccessDateTime"));
        game_details(g, t);
        bool app = strstr(field(t, "category"), "_app") != NULL;
        for (size_t j = 0; j < count(played); j++) {
            json_object *v = json_object_array_get_idx(played, j);
            if (strcasecmp(id, field(v, "titleId"))) continue;
            app |= strstr(field(v, "category"), "_app") != NULL;
            game_details(g, v);
            if (!g->date[0]) COPY(g->date, field(v, "lastPlayedDateTime"));
            if (!app && j < 50 && g->date[0] && g->title[0])
                recent[recents++] = *g;
            break;
        }
        if (app) continue;
        if (!g->title[0]) COPY(g->title, g->id);
        used++;
    }
    qsort(recent, recents, sizeof(Game), newest);
    qsort(catalog, used, sizeof(Game), alphabetical);
    SDL_LockMutex(w->lock);
    if (!w->duid[0] && valid_duid(field(device, "duid"))) {
        COPY(w->duid, field(device, "duid"));
        w->save_duid = true;
    }
    if (!w->name[0]) COPY(w->name, field(json_object_object_get(device, "device"), "name"));
    free(w->catalog);
    w->catalog = catalog;
    w->installed_count = used;
    w->installed = false;
    w->filter[0] = 0;
    w->page = 0;
    w->total = SDL_min(recents, GAME_LIMIT);
    w->count = w->recent_count = SDL_min(recents, GAME_LIMIT);
    memcpy(w->recent, recent, sizeof(w->recent));
    memcpy(w->games, w->recent, sizeof(w->games));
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

static json_object *concept_media(Worker *w, const char *concept_id)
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
    json_object_get(concept);
    json_object_put(doc);
    return concept;
}

static SDL_Surface *banner(Worker *w, const char *concept_id, bool *with_logo)
{
    json_object *concept = concept_media(w, concept_id);
    if (!concept) return NULL;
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
    json_object_put(concept);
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

static bool contains(const char *text, const char *filter)
{
    size_t n = strlen(filter);
    for (; *text; text++)
        if (!strncasecmp(text, filter, n)) return true;
    return false;
}

static bool matches(const Game *g, const char *filter)
{
    return !*filter || contains(g->title, filter) || contains(g->id, filter);
}

// Called with the worker idle or its lock held. Keep order fixed while
// resolving missing titles so paging does not repeat or skip entries.
static void select_page(Worker *w)
{
    Game *games = w->installed ? w->catalog : w->recent;
    int n = w->installed ? w->installed_count : w->recent_count;
    w->total = 0;
    for (int i = 0; i < n; i++)
        if (matches(&games[i], w->filter)) w->total++;
    w->page = SDL_clamp(w->page, 0, SDL_max(w->total - 1, 0) / GAME_LIMIT);
    int skip = w->page * GAME_LIMIT;
    w->count = 0;
    memset(w->games, 0, sizeof(w->games));
    for (int i = 0; i < n && w->count < GAME_LIMIT; i++) {
        if (!matches(&games[i], w->filter)) continue;
        if (skip > 0) {
            skip--;
            continue;
        }
        w->games[w->count++] = games[i];
    }
}

// Installed items with no game history can have only an NP title ID.
// Use the same public, unauthenticated media query as the backdrop.
static void load_details(Worker *w)
{
    int first = w->page * GAME_LIMIT;
    int end = w->filter[0] ? w->installed_count : first + w->count;
    bool changed = false;
    for (int i = w->filter[0] ? 0 : first; i < end && !stopped(w); i++) {
        Game *g = &w->catalog[i];
        bool unnamed = !strcmp(g->title, g->id);
        if (!g->concept_id[0] || (!unnamed && (g->url[0] || !matches(g, w->filter)))) continue;
        json_object *concept = concept_media(w, g->concept_id);
        if (!concept) continue;
        json_object *product = json_object_object_get(concept, "defaultProduct");
        const char *name = field(concept, "name");
        if (!*name) name = field(product, "name");
        if (unnamed && *name) COPY(g->title, name);
        if (!g->url[0]) {
            const char *image = media_url(json_object_object_get(concept, "media"), "MASTER");
            if (!*image) image = media_url(json_object_object_get(product, "media"), "MASTER");
            COPY(g->url, image);
        }
        json_object_put(concept);
        changed = true;
    }
    if (changed && !stopped(w)) {
        SDL_LockMutex(w->lock);
        select_page(w);
        SDL_UnlockMutex(w->lock);
    }
}

// Keep recents tied to page one. Older pages only supply dates, category,
// names and artwork for installed titles missing from that first page.
static json_object *history_for(Worker *w, json_object *device)
{
    json_object *installed = installed_titles(device);
    if (!count(installed)) return NULL;
    json_object *history = NULL;
    for (int page = 0; page < 10 && !stopped(w); page++) {
        char url[160];
        snprintf(url, sizeof(url),
                 "https://m.np.playstation.com/api/gamelist/v2/users/me/titles?limit=50&offset=%d",
                 page * 50);
        json_object *result = get(w, url, NULL);
        if (!result) break;
        json_object *titles = json_object_object_get(result, "titles");
        size_t received = count(titles);
        if (!page)
            history = result;
        else {
            json_object *list = json_object_object_get(history, "titles");
            for (size_t j = 0; j < received && j < 50; j++)
                json_object_array_add(list, json_object_get(json_object_array_get_idx(titles, j)));
            json_object_put(result);
        }
        if (received != 50) break;
        json_object *list = json_object_object_get(history, "titles");
        size_t covered = 0;
        for (size_t i = 0; i < count(installed); i++) {
            const char *id = field(json_object_array_get_idx(installed, i), "npTitleId");
            for (size_t j = 0; j < count(list); j++)
                if (!strcasecmp(id, field(json_object_array_get_idx(list, j), "titleId"))) {
                    covered++;
                    break;
                }
        }
        if (covered == count(installed)) break;
    }
    return history;
}

static int run(void *p)
{
    Worker *w = p;
    if (w->action == -5) {
        if (w->installed) load_details(w);
        goto covers;
    }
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
    if (!w->duid[0] && !w->name[0] && w->action != -2)
        discover(w);
    if (!w->duid[0] && !w->name[0]) {
        report(w, "Console unavailable. Use Play to connect locally.", "");
        goto done;
    }
    report(w, "Loading recently played games…", "");
    json_object *devices =
        get(w, NAV "clients?platform=PS5&includeFields=device,systemData&limit=10&offset=0", NULL);
    json_object *history = history_for(w, console_device(w, devices));
    bool ok = collect(w, devices, history);
    json_object_put(devices);
    json_object_put(history);
    if (!ok) {
        report(w, "No matching library available. Local play is still available.", "");
        goto done;
    }
    report(w, w->count ? "" : "No recent games found on this console.", "");
covers:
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
    if (!w->changed && !w->rejected && !w->save_duid && !(w->needs_name && w->online_id[0]))
        return true;
    json_object *root = json_object_from_file(w->path);
    json_object *entry = profile(root, w->account);
    if (entry && w->save_duid && !w->rejected && valid_duid(w->duid) &&
        !valid_duid(field(entry, "console_duid")) && !strcmp(w->host, field(root, "host")))
        json_object_object_add(entry, "console_duid", json_object_new_string(w->duid));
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
        w->changed = w->save_duid = false;
    return saved;
}
static void stop_covers(Worker *w)
{
    SDL_AtomicSet(&w->stop, 1);
    SDL_WaitThread(w->thread, NULL);
    w->thread = NULL;
    SDL_AtomicSet(&w->stop, 0);
    SDL_AtomicSet(&w->downloading, 0);
}

void library_request(Library *l, int game)
{
    Worker *w = l->worker;
    if (!w)
        return;
    if (w->thread && game >= 0 && SDL_AtomicGet(&w->downloading)) {
        stop_covers(w);
        // A filtered list may have gained matches while the UI was showing
        // the previous page. Always honor the exact selection on screen.
        if (game < l->count && w->action == -5) {
            w->count = l->count;
            memcpy(w->games, l->games, sizeof(w->games));
            for (int i = 0; i < w->count; i++) w->games[i].cover = NULL;
        }
    }
    if (w->thread) return;
    if (game >= 0 && (game >= l->count || game >= w->count ||
                      strcmp(l->games[game].id, w->games[game].id))) {
        l->working = l->loading_covers = false;
        COPY(l->message, "Game list changed. Select the game again.");
        return;
    }
    SDL_AtomicSet(&w->downloading, 0);
    if (l->unavailable && game != -2) {
        COPY(l->message, "QR sign-in unavailable in this build. Use local Play.");
        return;
    }
    if (game == -1 && w->last_fetch && SDL_GetTicks() - w->last_fetch < 30000) {
        COPY(l->message, "Please wait before trying again.");
        return;
    }
    if (game == -1 || game == -4 || (game != -5 && w->refresh[0]))
        w->last_fetch = SDL_GetTicks();
    w->action = game;
    SDL_AtomicSet(&w->finished, 0);
    w->connect = false;
    report(w,
           game >= 0                    ? "Asking your PS5 to start the game…"
           : (game == -1 || game == -4) ? "Preparing…"
                                        : "",
           "");
    if (game == -5) SDL_AtomicSet(&w->downloading, 1);
    w->thread = SDL_CreateThread(run, "library", w);
    l->working = w->thread != NULL;
    l->loading_covers = l->working && game == -5;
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
    if (valid_duid(field(entry, "console_duid"))) {
        COPY(w->duid, field(entry, "console_duid"));
        COPY(l->duid, w->duid);
    }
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
static void page_state(Library *l, const Worker *w)
{
    l->installed_count = w->installed_count;
    l->installed = w->installed;
    l->page = w->page;
    l->total = w->total;
    COPY(l->filter, w->filter);
}

bool library_browse(Library *l, bool installed, int page, const char *filter)
{
    Worker *w = l->worker;
    if (!w || l->unavailable) return false;
    if (w->thread) {
        if (!SDL_AtomicGet(&w->downloading)) return false;
        stop_covers(w);
    }
    if (!w->catalog) return false;
    for (int i = 0; i < GAME_LIMIT; i++) {
        SDL_FreeSurface(w->art[i]);
        w->art[i] = NULL;
    }
    SDL_FreeSurface(w->banner);
    w->banner = NULL;
    w->installed = installed;
    w->page = page;
    COPY(w->filter, filter ? filter : "");
    select_page(w);
    clear_games(l);
    page_state(l, w);
    l->count = w->count;
    memcpy(l->games, w->games, sizeof(l->games));
    library_request(l, -5);
    return true;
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
        free(w->catalog);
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
SDL_Texture *library_qr(SDL_Renderer *r, const char *code)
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
    COPY(l->duid, w->duid);
    page_state(l, w);
    if (strcmp(l->code, w->code)) {
        COPY(l->code, w->code);
        if (l->qr)
            SDL_DestroyTexture(l->qr);
        l->qr = l->code[0] ? library_qr(r, l->code) : NULL;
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
        w->count = w->installed_count = w->recent_count = 0;
        free(w->catalog);
        w->catalog = NULL;
        w->save_duid = false;
        l->total = l->installed_count = l->page = 0;
        l->installed = false;
        l->filter[0] = 0;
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
