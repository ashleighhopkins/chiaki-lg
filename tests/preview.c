#include <assert.h>
#include <sys/stat.h>
#include "../src/ui.c"
#include "../src/stream_menu.h"
#include "../src/pairing_ui.h"
#include <sys/socket.h>
#include <arpa/inet.h>
#include <curl/curl.h>
#include <chiaki/discovery.h>
#define socket(...) (-1)
#define curl_multi_perform(...) (abort(), CURLM_INTERNAL_ERROR)
#include "../src/library_private.h"
#define library_http disabled_http
#include "../src/library_http.c"
#undef library_http
#include "../src/library.c"
#undef socket
#undef curl_multi_perform
UIResult ui_pair_console(SDL_Renderer *r, const char *id, const char *host, const char *label,
                         PairingResult *out)
{
    (void)r;
    (void)id;
    (void)host;
    (void)label;
    (void)out;
    abort();
}
static int starts, polls, downloads;
static bool refused;
Response library_http(Worker *w, const char *url, const char *body, const char *bearer)
{
    (void)w;
    Response res = {.status = 200};
    if (!bearer && strstr(url, "/api/graphql/")) {
        assert(!body && strstr(url, "conceptRetrieveForMedia"));
        res.data = strdup("{\"data\":{\"conceptRetrieve\":{\"id\":\"2026\",\"media\":["
                          "{\"role\":\"BACKGROUND_LAYER_ART\",\"type\":\"IMAGE\",\"url\":\"https://"
                          "image.api.playstation.com/fixture\"},"
                          "{\"role\":\"HERO_CHARACTER\",\"type\":\"IMAGE\",\"url\":\"https://"
                          "image.api.playstation.com/fixture\"},"
                          "{\"role\":\"LOGO\",\"type\":\"IMAGE\",\"url\":\"https://"
                          "image.api.playstation.com/fixture\"}]}}}");
        res.size = strlen(res.data);
        return res;
    }
    if (!bearer) {
        assert(!body && !strcmp(url, "https://image.api.playstation.com/fixture"));
        size_t size;
        void *bytes = SDL_LoadFile("packaging/icon.png", &size);
        assert(bytes && receive(bytes, 1, size, &res) == size);
        SDL_free(bytes);
        downloads++;
        return res;
    }
    assert(!strcmp(bearer, "fixture"));
    if (!strcmp(url, "https://m.np.playstation.com/api/userProfile/v1/internal/users/1/profiles")) {
        res.data = strdup("{\"onlineId\":\"FixturePlayer\"}");
        res.size = strlen(res.data);
        return res;
    }
    if (body) {
        assert(!strcmp(url, NAV "commands"));
        json_object *packet = json_tokener_parse(body);
        json_object *detail = json_object_object_get(packet, "commandDetail");
        assert(!strcmp(field(detail, "platform"), "PS5") &&
               !strcmp(field(detail, "commandType"), "launchTitle"));
        assert(!strcmp(field(detail, "duid"), "selected"));
        json_object *ids =
            json_object_object_get(json_object_object_get(detail, "parameters"), "titleIds");
        assert(count(ids) == 1 &&
               !strcmp(json_object_get_string(json_object_array_get_idx(ids, 0)), "A"));
        json_object_put(packet);
        starts++;
        res.status = 202;
        res.data = strdup("{\"commandId\":\"demo\"}");
    } else {
        assert(strstr(url, "commandIds=demo&") && strstr(url, "commandStatus=executing,completed"));
        polls++;
        res.delay_ms = 1;
        res.data = strdup(refused      ? "{\"commandStatus\":\"failed\"}"
                          : polls == 1 ? "{\"command\":{\"commandStatus\":\"executing\"}}"
                                       : "{\"commands\":[{\"commandStatus\":\"completed\"}]}");
    }
    res.size = strlen(res.data);
    return res;
}

void app_log(const char *fmt, ...)
{
    (void)fmt;
}
void app_log_always(const char *fmt, ...)
{
    (void)fmt;
}
static SDL_Surface *canvas;
static SDL_Renderer *r;
static void snap(const char *name)
{
    SDL_RenderPresent(r);
    char file[512];
    snprintf(file, sizeof(file), "build-webos/screens/%s.bmp", name);
    assert(SDL_SaveBMP(canvas, file) == 0);
}
static void stream(void)
{
    box(r, 0, 0, 1920, 1080, 0, 0x435e78, 255);
    for (int i = 0; i < 1080; i++) {
        int y = 510 + 80 * cos(i * .009) + 35 * sin(i * .019);
        box(r, i * 2, y, 2, 1080 - y, 0, 0x293e47, 255);
    }
    box(r, 0, 723, 1920, 357, 0, 0x356372, 255);
    label(r, 1210, 52, 650, 26, MUTED, "Preview   /   Simulated stream");
}
static void check_config(void)
{
    char path[] = "build-webos/test.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    json_object *root =
        json_tokener_parse("{\"psn_account_id\":\"one\",\"profiles\":[{\"psn_account_id\":\"two\"}]}");
    assert(!config_save(path, root));
    json_object_put(root);
    chmod(path, 0777);
    AppConfig cfg;
    assert(!config_load(&cfg, path));
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);
    config_use_profile(&cfg, 1);
    assert(save_console(path, "fixture", &cfg));
    config_free(&cfg);
    assert(!config_load(&cfg, path) && cfg.profile == 1);
    Worker session = {.account = "two", .refresh = "synthetic", .changed = true};
    COPY(session.path, path);
    assert(store(&session));
    root = json_object_from_file(path);
    assert(!field(root, "library_token")[0]);
    assert(!strcmp(field(profile(root, "two"), "library_token"), "synthetic"));
    json_object_put(root);
    session.refresh[0] = 0;
    session.changed = true;
    COPY(session.access, "temporary fixture");
    session.expires = SDL_GetTicks() + 3600000;
    assert(store(&session));
    root = json_object_from_file(path);
    assert(!field(root, "library_access")[0]);
    assert(!field(profile(root, "two"), "library_token")[0]);
    assert(!strcmp(field(profile(root, "two"), "library_access"), session.access));
    assert(json_object_get_int64(json_object_object_get(profile(root, "two"), "library_until")) >
           time(NULL));
    json_object_put(root);
    Library restored = {0};
    library_open(&restored, &cfg, path);
    Worker *loaded = restored.worker;
    assert(!strcmp(loaded->access, session.access) && (Sint32)(loaded->expires - SDL_GetTicks()) > 0);
    library_close(&restored);
    Worker lookup = {.account = "AQAAAAAAAAA=", .access = "fixture", .needs_name = true};
    json_object *snapshot = account_info(&lookup, lookup.account, lookup.access);
    COPY(lookup.online_id, field(snapshot, "onlineId"));
    json_object_put(snapshot);
    assert(!strcmp(lookup.online_id, "FixturePlayer"));
    COPY(lookup.path, path);
    COPY(lookup.account, "two");
    assert(store(&lookup));
    root = json_object_from_file(path);
    assert(!strcmp(field(profile(root, "two"), "name"), "FixturePlayer"));
    assert(!strcmp(field(profile(root, "two"), "library_access"), session.access));
    assert(!*field(root, "name"));
    json_object_put(root);
    COPY(lookup.online_id, "DoNotReplace");
    assert(store(&lookup));
    root = json_object_from_file(path);
    assert(!strcmp(field(profile(root, "two"), "name"), "FixturePlayer"));
    json_object_put(root);
    puts("Verified online ID recovery, profile isolation and existing label preservation");
    session.rejected = true;
    assert(store(&session));
    root = json_object_from_file(path);
    assert(!field(profile(root, "two"), "library_token")[0]);
    assert(!field(profile(root, "two"), "library_access")[0]);
    puts("Time-limited profile isolation, reload and rejection passed");
    json_object_put(root);
    session.rejected = false;
    session.changed = true;
    COPY(session.device, "fixture-device");
    COPY(session.session, "fixture-long-session");
    COPY(session.remote, "fixture-remote");
    COPY(session.access, "fixture-app");
    session.expires = SDL_GetTicks() + 3600000;
    assert(store(&session));
    root = json_object_from_file(path);
    json_object *saved = profile(root, "two");
    assert(*field(saved, "psn_session_v1") && !*field(saved, "library_access") &&
           !*field(saved, "library_token"));
    assert(!strstr(json_object_to_json_string(root), "fixture-long-session"));
    assert(!strstr(json_object_to_json_string(root), "fixture-app"));
    assert(!*field(root, "psn_session_v1"));
    json_object_put(root);
    library_open(&restored, &cfg, path);
    loaded = restored.worker;
    assert(restored.persistent && !strcmp(loaded->session, session.session) &&
           !strcmp(loaded->device, session.device));
    library_close(&restored);
    session.rejected = true;
    assert(store(&session));
    root = json_object_from_file(path);
    assert(!*field(profile(root, "two"), "psn_session_v1"));
    assert(!strcmp(field(profile(root, "two"), "psn_refresh_token"), "fixture-remote"));
    char keypath[128];
    snprintf(keypath, sizeof(keypath), "%s.private/key", path);
    assert(!unlink(keypath));
    snprintf(keypath, sizeof(keypath), "%s.private", path);
    assert(!rmdir(keypath));
    puts("Persistent launcher sign-in, atomic config reload and per-profile removal passed");
    json_object_object_add(profile(root, "two"), "psn_account_id",
                           json_object_new_string("replacement"));
    assert(!config_save(path, root));
    json_object_put(root);
    config_free(&cfg);
    assert(!config_load(&cfg, path) && cfg.last_profile_changed);
    config_free(&cfg);
    unlink(path);
}
static void check_library(void)
{
    Worker w = {.lock = SDL_CreateMutex(), .name = "Living room"};
    json_object *dev =
        json_tokener_parse("{\"clients\":[{\"platform\":\"PS5\",\"device\":{\"name\":\"Living "
                           "room\"},\"systemData\":{\"installedTitles\":{\"titles\":[{\"npTitleId\":"
                           "\"A_00\"},{\"npTitleId\":\"B\"}]}}}]}");
    json_object *games =
        json_tokener_parse("{\"titles\":[{\"titleId\":\"A_00\",\"lastPlayedDateTime\":\"2026-01-01\","
                           "\"name\":\"Old\"},{\"titleId\":\"X\",\"name\":\"Elsewhere\"},{\"titleId\":"
                           "\"B\",\"lastPlayedDateTime\":\"2026-03-01\",\"localizedName\":\"New\"}]}");
    assert(collect(&w, dev, games) && w.count == 2 && !strcmp(w.games[0].title, "New") &&
           !strcmp(w.games[1].id, "A"));
    json_object *a = json_object_object_get(dev, "clients");
    json_object_array_add(a, json_object_get(json_object_array_get_idx(a, 0)));
    assert(!collect(&w, dev, games));
    assert(!artwork_url("https://image.api.playstation.com.example.org/foo"));
    assert(artwork_url("https://image.api.playstation.com/foo"));
    assert(!art_decode((unsigned char *)"broken", 6, COVER));
    size_t bytes;
    unsigned char *image = SDL_LoadFile("packaging/icon.png", &bytes);
    assert(image);
    SDL_Surface *cover = art_decode(image, bytes, COVER);
    assert(cover && cover->w == 384 && cover->h == 384);
    SDL_Surface *portrait = art_decode(image, bytes, AVATAR);
    assert(portrait && portrait->w == 88 && ((unsigned char *)portrait->pixels)[3] == 0);
    SDL_FreeSurface(portrait);
    assert(artwork_url("https://static-resource.np.community.playstation.net/fixture"));
    assert(!artwork_url("https://static-resource.np.community.playstation.net.bad/fixture"));
    SDL_FreeSurface(cover);
    SDL_free(image);
    assert(!launch(&w));
    strcpy(w.access, "fixture");
    strcpy(w.duid, "selected");
    w.action = 1;
    assert(launch(&w) && starts == 1 && polls == 2);
    refused = true;
    assert(!launch(&w) && starts == 2 && polls == 3);
    char dir[] = "build-webos/cache.XXXXXX";
    assert(mkdtemp(dir));
    snprintf(w.path, sizeof(w.path), "%s/local", dir);
    for (int i = 0; i < 2; i++) {
        SDL_Surface *art = fetch_art(&w, 0, "https://image.api.playstation.com/fixture", COVER);
        assert(art && art->w == 384 && downloads == 1);
        SDL_FreeSurface(art);
    }
    char file[1100];
    snprintf(file, sizeof(file), "%s.cover0", w.path);
    struct stat st;
    assert(!stat(file, &st) && (st.st_mode & 0777) == 0600);
    unlink(file);
    bool logo = false;
    assert(!banner(&w, "2026&other", &logo));
    assert(!banner(&w, "2027", &logo));
    SDL_Surface *panel = banner(&w, "2026", &logo);
    assert(panel && logo && panel->w == 1712 && panel->h == 378 && downloads == 4);
    assert(((unsigned char *)panel->pixels)[3] == 0);
    SDL_FreeSurface(panel);
    panel = banner(&w, "2026", &logo);
    assert(panel && downloads == 4);
    SDL_FreeSurface(panel);
    for (int slot = GAME_LIMIT; slot < GAME_LIMIT + 3; slot++) {
        snprintf(file, sizeof(file), "%s.cover%d", w.path, slot);
        unlink(file);
    }
    assert(!rmdir(dir));
    puts("Layer selection, concept matching, masking and cache reuse passed");
    puts("Offline title start, failure and cached image checks passed");
    Response res = {0};
    char correlation[] = "X-Psn-Can-Frequency-Control: 3\r\n";
    header(correlation, 1, strlen(correlation), &res);
    assert(res.delay_ms == 3000);
    assert(!receive("x", 1, 4194305, &res));
    json_object_put(dev);
    json_object_put(games);
    free(w.catalog);
    SDL_DestroyMutex(w.lock);
}

static void send_key(int sym)
{
    SDL_Event e = {.type = SDL_KEYDOWN};
    e.key.keysym.sym = sym;
    assert(SDL_PushEvent(&e) == 1);
}
static int drive(void *unused)
{
    (void)unused;
    SDL_Delay(100);
    send_key(SDLK_UP);
    SDL_Delay(100);
    send_key(SDLK_UP);
    send_key(SDLK_RIGHT);
    send_key(SDLK_RETURN);
    send_key(SDLK_RETURN);
    return 0;
}

static void check_import(void)
{
    char dir[] = "build-webos/import-test.XXXXXX";
    assert(mkdtemp(dir));
    char ini[160], path[160], done[180];
    snprintf(ini, sizeof(ini), "%s/fixture.ini", dir);
    snprintf(done, sizeof(done), "%s.imported", ini);
    snprintf(path, sizeof(path), "%s/fixture.json", dir);
    AppConfig cfg;
    assert(!config_load(&cfg, path));
    config_free(&cfg);
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(ini, "w");
        assert(f);
        fprintf(
            f,
            "[settings]\npsn_account_id=%s\n[registered_hosts]\n1\\rp_regist_key=@ByteArray(12345678)\n"
            "1\\rp_key=@ByteArray(abcdefghijklmnop)\n1\\server_mac=@ByteArray(ABCDEF)\n",
            i ? "AgAAAAAAAAA=" : "AQAAAAAAAAA=");
        fclose(f);
        assert(config_try_import_chiaki_ini(ini, path, "192.0.2.3") == CI_SUCCESS);
        assert(!config_load(&cfg, path) && cfg.profile_count == i + 1 && cfg.profile == i);
        assert(!strcmp(cfg.profiles[0].psn_account_id_b64, "AQAAAAAAAAA="));
        config_free(&cfg);
    }
    json_object *before = json_object_from_file(path);
    FILE *f = fopen(ini, "w");
    assert(f);
    fputs("[settings]\npsn_account_id=invalid\n", f);
    fclose(f);
    assert(config_try_import_chiaki_ini(ini, path, "192.0.2.4") == CI_PARSE_ERROR);
    json_object *after = json_object_from_file(path);
    assert(json_object_equal(before, after));
    json_object_put(before);
    json_object_put(after);
    unlink(path);
    unlink(ini);
    unlink(done);
    rmdir(dir);
    puts("PASS legacy imports retain existing players and roll back on parse failure");
}

static void check_route_consent(void)
{
    send_key(SDLK_RETURN);
    assert(confirm_internet(r) == 0);
    send_key(SDLK_RIGHT);
    send_key(SDLK_ESCAPE);
    assert(confirm_internet(r) == 0);
    send_key(SDLK_RIGHT);
    send_key(SDLK_RETURN);
    assert(confirm_internet(r) == 1);
    puts("PASS Internet Play defaults to Cancel and requires an explicit choice");
}
static void check_launcher(void)
{
    SDL_Event button = {.type = SDL_CONTROLLERBUTTONDOWN};
    button.cbutton.button = SDL_CONTROLLER_BUTTON_A;
    assert(ok(menu_key(button)));
    button.cbutton.button = SDL_CONTROLLER_BUTTON_B;
    assert(back(menu_key(button)));
    char path[] = "build-webos/menu.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    json_object *root =
        json_tokener_parse("{\"host\":\"192.0.2.1\",\"psn_account_id\":\"one\",\"rp_key\":\"fixture\","
                           "\"registered_key\":\"test-only\",\"profiles\":[{\"psn_account_id\":\"two\","
                           "\"registered_key\":\"test-only\",\"rp_key\":\"fixture\"}]}");
    assert(!config_save(path, root));
    json_object_put(root);
    AppConfig cfg;
    assert(!config_load(&cfg, path));
    SDL_Thread *driver = SDL_CreateThread(drive, "keys", NULL);
    assert(driver && ui_run_registration(r, &cfg, path, NULL, NULL) == UI_RESULT_CONNECT);
    SDL_WaitThread(driver, NULL);
    assert(cfg.profile == 1);
    config_free(&cfg);
    assert(!config_load(&cfg, path) && cfg.profile == 1);
    send_key(SDLK_ESCAPE);
    assert(ui_run_registration(r, &cfg, path, NULL, NULL) == UI_RESULT_QUIT);
    assert(!cfg.auto_bitrate && cfg.video_bitrate == 15000);
    for (int pass = 0; pass < 2; pass++) {
        send_key(SDLK_DOWN);
        send_key(SDLK_DOWN);
        send_key(SDLK_RETURN);
        send_key(SDLK_ESCAPE);
        ui_run_settings(r, &cfg, path);
        config_free(&cfg);
        assert(!config_load(&cfg, path) && cfg.profile == 1);
        assert(cfg.video_bitrate == 15000 && cfg.auto_bitrate == (pass == 0));
        assert(ui_find_bitrate_idx(&cfg) == (pass == 0 ? AUTO_BITRATE : 2));
    }
    puts("Auto, manual and profile persistence passed");
    for (int i = 0; i < 9; i++) {
        send_key(SDLK_RIGHT);
        send_key(SDLK_DOWN);
    }
    send_key(SDLK_RETURN);
    ui_run_settings(r, &cfg, path);
    config_free(&cfg);
    assert(!config_load(&cfg, path) && cfg.profile == 1);
    assert(cfg.video_height == 1440 && cfg.video_fps == 30 && cfg.video_bitrate == 25000 &&
           !strcmp(cfg.video_codec, "h265_hdr") && !cfg.ps5 && !cfg.wakeup && !cfg.sleep_on_exit &&
           cfg.hw_decode);
    config_free(&cfg);
    unlink(path);
}
static void check_panel(void)
{
    AppConfig cfg = {.vibration = 100, .brightness = 100, .trigger_effects = true};
    StreamMenu m;
    StatsOverlay o = {
        .fps = 59.94f, .repaired = 18, .unrecovered = 2, .history_count = 60, .history_pos = 0};
    COPY(o.picture, "Received 1920x1080  HEVC HDR10   •   Requested 3840x2160 at 60 fps");
    COPY(o.transport, "Takion 20   •   Setup RTT 4.2 ms   •   Auto next 15 Mbps");
    for (int i = 0; i < 60; i++) {
        o.history[i][0] = 8 + 4 * sin(i / 5.0) + 2 * cos(i / 1.3);
        o.history[i][1] = (i == 39 || i == 41) ? 2.6 : 0.15;
        o.history[i][2] = 2.0 + sin(i / 2.0);
        o.history[i][3] = 5.0 + sin(i / 3.0);
    }
    stream_menu_open(&m, true, true);
    assert(stream_menu_pointer(&m, 1200, 750, true) == SDLK_RETURN);
    assert(stream_menu_key(&m, &cfg, SDLK_RETURN, false) == MENU_SEATS && m.page == MENU_PLAYERS);
    stream_menu_open(&m, true, true);
    m.mic = 0;
    assert(stream_menu_key(&m, &cfg, SDLK_RETURN, true) == MENU_NONE);
    assert(stream_menu_key(&m, &cfg, SDLK_ESCAPE, false) == MENU_RESUME);
    stream();
    stream_menu_render(r, &m, &cfg, &o);
    snap("controls");
    stream_menu_open(&m, true, false);
    for (int i = 0; i < 4; i++)
        stream_menu_key(&m, &cfg, SDLK_DOWN, false);
    assert(stream_menu_key(&m, &cfg, SDLK_RETURN, false) == MENU_NONE && m.page == MENU_PAD);
    assert(stream_menu_key(&m, &cfg, SDLK_LEFT, false) == MENU_ADJUST && cfg.vibration == 90);
    stream();
    stream_menu_render(r, &m, &cfg, &o);
    snap("tuning");
    assert(!cfg.touchpad_click_only);
    assert(stream_menu_pointer(&m, 1250, 590, true) == SDLK_RETURN && m.row == 4);
    assert(stream_menu_key(&m, &cfg, SDLK_RETURN, false) == MENU_ADJUST && cfg.touchpad_click_only);
    assert(stream_menu_key(&m, &cfg, SDLK_LEFT, false) == MENU_ADJUST && !cfg.touchpad_click_only);
    assert(stream_menu_pointer(&m, 1250, 680, true) == SDLK_RETURN && m.row == 5);
    assert(stream_menu_key(&m, &cfg, SDLK_ESCAPE, false) == MENU_SAVE);
    m.dirty = false;
    stream_menu_key(&m, &cfg, SDLK_DOWN, false);
    stream_menu_key(&m, &cfg, SDLK_RETURN, false);
    assert(m.page == MENU_GRAPH && stream_menu_key(&m, &cfg, SDLK_RETURN, false) == MENU_STATS);
    stream();
    stream_menu_render(r, &m, &cfg, &o);
    snap("diagnostics");
    stream_menu_key(&m, &cfg, SDLK_ESCAPE, false);
    stream_menu_key(&m, &cfg, SDLK_DOWN, false);
    stream_menu_key(&m, &cfg, SDLK_RETURN, false);
    assert(m.page == MENU_END && m.row == 0);
    stream();
    stream_menu_render(r, &m, &cfg, &o);
    snap("end");
    assert(stream_menu_key(&m, &cfg, SDLK_RETURN, false) == MENU_NONE && m.page == MENU_ROOT);
    stream_menu_key(&m, &cfg, SDLK_RETURN, false);
    stream_menu_key(&m, &cfg, SDLK_DOWN, false);
    assert(stream_menu_key(&m, &cfg, SDLK_RETURN, false) == MENU_DISCONNECT);
    stream_menu_key(&m, &cfg, SDLK_DOWN, false);
    assert(stream_menu_key(&m, &cfg, SDLK_RETURN, false) == MENU_SLEEP);
    puts("PASS stream controls, tuning, diagnostics, cancel and explicit power choice");
}
int main(void)
{
    assert(!SDL_Init(SDL_INIT_TIMER | SDL_INIT_EVENTS));
    check_config();
    check_library();
    canvas = SDL_CreateRGBSurfaceWithFormat(0, 1920, 1080, 32, SDL_PIXELFORMAT_ARGB8888);
    r = SDL_CreateSoftwareRenderer(canvas);
    assert(r);
    check_import();
    check_route_consent();
    check_launcher();
    check_panel();
    AppProfile profiles[] = {{.name = "Morgan"}, {.name = "Alex"}};
    AppConfig cfg = {
        .profiles = profiles, .profile_count = 2, .ps5 = true, .wakeup = true, .hw_decode = true};
    Library l = {.console = "Living room", .state = "Ready"};
    Home h = {0};
    l.unavailable = false;
    home_screen(r, &cfg, &h, &l);
    snap("home");
    setup_render(r, &cfg, 0, 1);
    snap("setup-options");
    render_internet(r, false);
    snap("internet");
    strcpy(h.notice, "Connecting in 5 s     •     Press any button to cancel");
    home_screen(r, &cfg, &h, &l);
    snap("countdown");
    h.notice[0] = 0;
    move_focus(&h, &cfg, &l, 0, -1);
    move_focus(&h, &cfg, &l, 1, 0);
    assert(h.focus == PROFILE && h.person == 1 && cfg.profile == 0);
    home_screen(r, &cfg, &h, &l);
    snap("profiles");
    h.focus = PLAY;
    cfg.profile_count = 1;
    strcpy(l.state, "Standby");
    home_screen(r, &cfg, &h, &l);
    snap("standby");
    strcpy(l.state, "Unreachable");
    home_screen(r, &cfg, &h, &l);
    snap("offline");
    cfg.profile_count = 2;
    strcpy(l.state, "Ready");
    h.focus = ADDRESS;
    home_screen(r, &cfg, &h, &l);
    snap("setup");
    h.focus = EDIT;
    home_screen(r, &cfg, &h, &l);
    snap("address");
    ui_render_settings_screen(r, &cfg, SET_CODEC, "Saved", 1, 1, 2, 1, 2);
    snap("settings");
    ui_render_settings_screen(r, &cfg, SET_CODEC, "", 1, 1, 2, 2, 2);
    snap("hdr-auto");
    cfg.auto_bitrate = true;
    ui_render_settings_screen(r, &cfg, SET_BITRATE, "Saved", 1, 1, AUTO_BITRATE, 1, 2);
    snap("auto");
    cfg.auto_bitrate = false;
    render_pin_prompt(r, false, 0, 0);
    snap("pin");
    render_pin_prompt(r, true, 0, 9);
    snap("retry");
    ui_render_status(r, "Connecting", "Please wait");
    snap("connecting");
    ui_render_status(r, "Waking console", "Please wait");
    snap("waking");
    ui_render_status(r, "Could not connect", "Retrying in 3 s   •   Back to cancel");
    snap("failed");
    ui_render_loading(r, "Starting stream");
    snap("starting");
    ui_render_status(r, "Reconnecting", "Attempt 2 of 5   •   Back to cancel");
    snap("reconnect");
    ui_render_status(r, "Disconnected", "Connection to the console was lost");
    snap("disconnect");
    stream();
    ui_render_stats_overlay(
        r,
        "1080p   •   HEVC   •   60 fps\nBitrate     15.0 Mbps\nLatency    4.2 ms\nPacket loss    0.0%");
    snap("stats");
    stream();
    ui_render_stats_overlay(
        r,
        "Auto: requested 15 Mbps\nVideo loss: 3.2%   Next: 10 Mbps\nVideo: 1920x1080  H.265\nBitrate: "
        "8.90 Mbps  (V 8.70 / A 0.20)\nFPS: 59.9\nLatency: ~4 ms (SS4S avg)\nVideo feed errors: 0");
    snap("auto-stats");
    stream();
    ui_render_hint(r, "Press UP on remote for stream stats", 1);
    snap("hint");
    l.unavailable = false;
    h.focus = LOGIN;
    strcpy(l.message, "Scan and approve on your phone.   •   Preview only");
    char offline[192];
    snprintf(offline, sizeof(offline), "OFFLINE PREVIEW ONLY - NO ACCOUNT - NO SIGN IN %0128d", 0);
    l.qr = library_qr(r, offline);
    l.working = true;
    home_screen(r, &cfg, &h, &l);
    snap("qr");
    SDL_DestroyTexture(l.qr);
    l.qr = NULL;
    l.working = false;
    l.unavailable = false;
    h.focus = ACCOUNT;
    strcpy(l.message, "Session expired. Sign in again or play locally.");
    home_screen(r, &cfg, &h, &l);
    snap("unavailable");
    const char *titles[] = {"Aurora", "Solar Circuit", "Alpine", "Nightfall", "Mirage"};
    int colors[] = {0x216d90, 0xa24237, 0x22867d, 0x373773, 0xac663d};
    for (int i = 0; i < 5; i++) {
        Game *g = &l.games[i];
        COPY(g->title, titles[i]);
        box(r, 0, 0, 384, 384, 0, colors[i], 255);
        for (int j = 0; j < 9; j++)
            box(r, 35 + j * 12, 18 + j * 11, 310 - j * 24, 310 - j * 24, 155 - j * 12,
                j % 2 ? colors[i] : 0xffedb5, 210);
        label(r, 0, 311, -384, 43, WHITE, titles[i]);
        SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(canvas->pixels, 384, 384, 32, canvas->pitch,
                                                            SDL_PIXELFORMAT_ARGB8888);
        g->cover = SDL_CreateTextureFromSurface(r, s);
        SDL_FreeSurface(s);
    }
    l.unavailable = false;
    l.count = 5;
    l.installed_count = l.total = 5;
    l.signed_in = true;
    l.working = false;
    l.message[0] = 0;
    h.focus = GAMES;
    home_screen(r, &cfg, &h, &l);
    snap("games");
    library_grid_render(r, &l, 2, NULL, 0);
    snap("installed");
    library_grid_render(r, &l, -1, "RACE", 39);
    snap("search");
    SDL_Surface *bg = SDL_CreateRGBSurfaceWithFormat(0, 1712, 378, 32, SDL_PIXELFORMAT_RGBA32);
    SDL_FillRect(bg, NULL, SDL_MapRGBA(bg->format, 58, 118, 165, 255));
    for (int x = 0; x < 1712; x++) {
        int y = 185 + 55 * cos(x * .013) + 30 * sin(x * .035);
        SDL_FillRect(bg, &(SDL_Rect){x, y, 1, 378 - y}, SDL_MapRGBA(bg->format, 40, 77, 121, 255));
    }
    l.banner = art_texture(r, art_banner(bg, NULL, NULL));
    SDL_FreeSurface(bg);
    home_screen(r, &cfg, &h, &l);
    snap("layered");
    h.focus = START;
    strcpy(l.message, "Asking your PS5 to start the game…");
    l.working = true;
    home_screen(r, &cfg, &h, &l);
    snap("launch");
    library_close(&l);
    paint_free();
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(canvas);
    SDL_Quit();
    puts("Preview checks passed");
    return 0;
}
