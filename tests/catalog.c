#include <assert.h>
#include "../src/library_private.h"
#include <sys/socket.h>
#include <arpa/inet.h>
#include <chiaki/discovery.h>
#define socket(...) (-1)
#include "../src/library.c"
#undef socket

#define CONSOLE_ID "1200000000000000000000000000000000000000000000000000000000000000"
static int launches, queries;
static const char *expected;

bool sign_in_available(void) { return true; }
bool sign_in(Worker *w) { (void)w; abort(); }
bool renew(Worker *w) { (void)w; abort(); }
void app_log(const char *fmt, ...) { (void)fmt; }
void app_log_always(const char *fmt, ...) { (void)fmt; }

void discard(Response *r)
{
    free(r->data);
    memset(r, 0, sizeof(*r));
}

Response library_http(Worker *w, const char *url, const char *body, const char *bearer)
{
    (void)w;
    const char *reply = NULL;
    if (!bearer) {
        if (!strcmp(url, "https://image.api.playstation.com/synthetic"))
            return (Response){.status = 404};
        assert(!body && strstr(url, "operationName=conceptRetrieveForMedia") && strstr(url, "%2242%22"));
        queries++;
        reply = "{\"data\":{\"conceptRetrieve\":{\"id\":\"42\",\"name\":\"Never Played\","
                "\"media\":[{\"type\":\"IMAGE\",\"role\":\"MASTER\","
                "\"url\":\"https://image.api.playstation.com/synthetic\"}]}}}";
    } else if (body) {
        assert(!strcmp(url, NAV "commands"));
        json_object *doc = json_tokener_parse(body);
        json_object *detail = json_object_object_get(doc, "commandDetail");
        assert(!strcmp(field(detail, "duid"), CONSOLE_ID));
        json_object *params = json_object_object_get(detail, "parameters");
        json_object *ids = json_object_object_get(params, "titleIds");
        assert(count(ids) == 1 && !strcmp(json_object_get_string(json_object_array_get_idx(ids, 0)), expected));
        launches++;
        json_object_put(doc);
        reply = "{\"commandId\":\"fixture\"}";
    } else {
        assert(strstr(url, "commandIds=fixture"));
        reply = "{\"commandStatus\":\"completed\"}";
    }
    return (Response){.status = 200, .data = strdup(reply), .size = strlen(reply)};
}

static void settle(Library *l)
{
    AppConfig cfg = {0};
    int attempts = 1000;
    while (l->working && attempts--) {
        library_update(l, NULL, &cfg);
        SDL_Delay(1);
    }
    assert(!l->working);
}

int main(void)
{
    Worker *w = calloc(1, sizeof(*w));
    assert(w);
    w->lock = SDL_CreateMutex();
    w->ps5 = true;
    COPY(w->name, "Console");
    COPY(w->access, "fixture");
    char path[] = "build-webos/catalog-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    COPY(w->path, path);
    COPY(w->account, "second");
    json_object *root = json_tokener_parse(
        "{\"psn_account_id\":\"first\",\"profiles\":[{\"psn_account_id\":\"second\"}]}");
    assert(!config_save(path, root));
    json_object_put(root);
    w->expires = SDL_GetTicks() + 60000;
    Library l = {.worker = w};
    json_object *dev = json_tokener_parse(
        "{\"clients\":[{\"platform\":\"PS5\",\"device\":{\"name\":\"Console\"},\"duid\":\"" CONSOLE_ID "\","
        "\"systemData\":{\"installedTitles\":{\"titles\":[{\"npTitleId\":\"GAME_00\",\"conceptId\":42},"
        "{\"npTitleId\":\"game_00\"},{\"npTitleId\":\"TV\"}]}}}]}");
    json_object *installed = installed_titles(console_device(w, dev));
    for (int i = 0; i < 14; i++) {
        char row[128];
        snprintf(row, sizeof(row), "{\"npTitleId\":\"A%02d_00\",\"name\":\"Alpha %02d\"}", i, i);
        json_object_array_add(installed, json_tokener_parse(row));
    }
    json_object *history = json_tokener_parse(
        "{\"titles\":[{\"titleId\":\"A00_00\",\"lastPlayedDateTime\":\"2025-12-01\"},"
        "{\"titleId\":\"TV\",\"category\":\"ps5_app\"},{\"titleId\":\"elsewhere\"}]}");
    assert(collect(w, dev, history));
    assert(w->count == 1 && w->installed_count == 15);
    assert(w->save_duid && store(w));
    root = json_object_from_file(path);
    assert(!*field(root, "console_duid"));
    assert(!strcmp(field(profile(root, "second"), "console_duid"), CONSOLE_ID));
    json_object_put(root);
    w->name[0] = 0;
    assert(console_device(w, dev));
    assert(library_browse(&l, true, 0, ""));
    settle(&l);
    assert(l.total == 15 && l.count == GAME_LIMIT && !queries);
    assert(library_browse(&l, true, 1, l.filter));
    settle(&l);
    assert(l.count == 3 && !strcmp(l.games[2].title, "Never Played"));
    assert(!strcmp(l.games[2].url, "https://image.api.playstation.com/synthetic"));
    assert(library_browse(&l, true, 1, "pLaYeD"));
    settle(&l);
    assert(l.page == 0 && l.count == 1 && !strcmp(l.games[0].id, "GAME"));
    expected = "GAME";
    library_request(&l, 0);
    settle(&l);
    assert(l.connect && launches == 1);
    assert(library_browse(&l, true, 0, "absent"));
    settle(&l);
    assert(!l.count && l.installed_count == 15);
    assert(library_browse(&l, false, 0, ""));
    settle(&l);
    assert(l.count == 1 && !strcmp(l.games[0].title, "Alpha 00"));
    assert(collect(w, dev, NULL) && !w->count);
    assert(library_browse(&l, true, 0, "never"));
    settle(&l);
    assert(l.count == 1 && !strcmp(l.games[0].id, "GAME"));
    json_object_put(dev);
    json_object_put(history);
    library_close(&l);
    AppConfig cfg = {.psn_account_id_b64 = "second"};
    library_open(&l, &cfg, path);
    assert(!strcmp(l.duid, CONSOLE_ID));
    library_close(&l);
    unlink(path);
    return 0;
}
