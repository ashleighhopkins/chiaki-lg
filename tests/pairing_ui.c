// Standalone software renderer test. Link paint.c and art.c, never pairing.c.
#include "../src/pairing_ui.c"
#include <assert.h>

static PairingHost fixture[] = {
    {.host="192.0.2.3", .name="Living room", .mac="02:03:04:05:06:07", .ps5=true},
    {.host="192.0.2.4", .name="Bedroom", .mac="02:03:04:05:06:08", .standby=true}
};
static bool scanning, active;
static int starts;
static const char *account = "fixture-account";

bool pairing_scan(void) { assert(!active); return scanning = true; }
int pairing_hosts(PairingHost *out, int capacity)
{
    assert(scanning && capacity >= 2);
    memcpy(out, fixture, sizeof(fixture));
    return 2;
}
bool pairing_start(const PairingHost *h, const char *id, const char *pin)
{
    assert(!scanning && !active && !strcmp(id, account));
    assert(h->ps5 && !strcmp(h->host, "192.0.2.3") && !strcmp(pin, "00000001"));
    starts++;
    return active = true;
}
PairingState pairing_poll(PairingResult *out)
{
    assert(active);
    active = false;
    out->console = fixture[0];
    return PAIRING_SUCCESS;
}
void pairing_stop(void) { active = scanning = false; }

static void render(SDL_Renderer *r, SDL_Surface *canvas, PairUI *ui, const char *name)
{
    draw_pairing(r, ui, "Jamie");
    SDL_RenderPresent(r);
    const char *dir = getenv("PAIRING_TEST_DIR");
    if (dir) {
        char file[512];
        snprintf(file, sizeof(file), "%s/%s.bmp", dir, name);
        assert(SDL_SaveBMP(canvas, file) == 0);
    }
}

static Uint32 timeout(Uint32 interval, void *user)
{
    (void)interval;
    (void)user;
    SDL_Event event = {.type = SDL_QUIT};
    SDL_PushEvent(&event);
    return 0;
}

static void key(SDL_Keycode symbol)
{
    SDL_Event event = {.type = SDL_KEYDOWN};
    event.key.keysym.sym = symbol;
    assert(SDL_PushEvent(&event) > 0);
}

int main(void)
{
    assert(!SDL_Init(SDL_INIT_TIMER | SDL_INIT_EVENTS));
    SDL_Surface *canvas = SDL_CreateRGBSurfaceWithFormat(0, 1920, 1080, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Renderer *r = SDL_CreateSoftwareRenderer(canvas);
    assert(r);
    PairUI ui = {.replace = true};
    change_page(&ui, CHOOSE);
    refresh(&ui);
    render(r, canvas, &ui, "choose");
    PairingHost tmp = fixture[1];
    fixture[1] = fixture[0];
    fixture[0] = tmp;
    refresh(&ui);
    assert(ui.focus == 1);
    pair_action(&ui, SDLK_UP, account);
    pair_action(&ui, SDLK_RETURN, account);
    assert(ui.page == CHOOSE && ui.error);
    pair_action(&ui, SDLK_DOWN, account);
    pair_action(&ui, SDLK_RETURN, account);
    assert(ui.page == CONFIRM && !scanning && !starts);
    render(r, canvas, &ui, "confirm");
    pair_action(&ui, SDLK_RETURN, account);
    assert(ui.page == CODE);
    for (int i = 0; i < 7; i++) pair_action(&ui, SDLK_0, account);
    render(r, canvas, &ui, "code");
    pair_action(&ui, SDLK_1, account);
    assert(ui.focus == 12 && !starts);
    pair_action(&ui, SDLK_RETURN, account);
    assert(ui.page == LINKING && active && starts == 1 && !memcmp(ui.pin, (char[9]){0}, 9));
    render(r, canvas, &ui, "busy");
    pair_action(&ui, SDLK_ESCAPE, account);
    assert(ui.page == CONFIRM && !active);
    change_page(&ui, FAILED);
    render(r, canvas, &ui, "failed");
    pair_action(&ui, SDLK_RETURN, account);
    assert(ui.page == CODE && !ui.pin[0]);
    change_page(&ui, ADDRESS);
    for (const char *p = "192.0.2."; *p; p++) pair_action(&ui, *p, account);
    ui.focus = 12;
    pair_action(&ui, SDLK_RETURN, account);
    assert(ui.error && ui.page == ADDRESS);
    pair_action(&ui, SDLK_3, account);
    render(r, canvas, &ui, "manual");
    pair_action(&ui, SDLK_RIGHT, account);
    pair_action(&ui, SDLK_RETURN, account);
    assert(ui.page == CONFIRM && !ui.selected.ps5 && !ui.selected.mac[0]);
    assert(!strcmp(display_name(&ui.selected), "PS4"));
    assert(!strcmp(display_name(&(PairingHost){.name="192.0.2.3",.ps5=true}), "PS5"));
    PairingResult out = {0};
    SDL_TimerID timer = SDL_AddTimer(2000, timeout, NULL);
    assert(timer);
    key(SDLK_ESCAPE);
    assert(ui_pair_console(r, account, NULL, "Jamie", &out) == UI_RESULT_QUIT && !scanning);
    SDL_Event drained;
    while (SDL_PollEvent(&drained)) {}
    key(SDLK_RETURN);
    for (int i = 0; i < 4; ++i) key(SDLK_DOWN);
    key(SDLK_RETURN);
    key(SDLK_RETURN);
    for (int i = 0; i < 7; ++i) key(SDLK_0);
    key(SDLK_1);
    key(SDLK_RETURN);
    fixture[0] = fixture[1];
    assert(ui_pair_console(r, account, "192.0.2.3", "Jamie", &out) == UI_RESULT_CONNECT);
    assert(starts == 2 && !active && !scanning && out.console.ps5);
    SDL_Event close_event = {.type=SDL_QUIT};
    assert(SDL_PushEvent(&close_event) > 0);
    assert(ui_pair_console(r, account, NULL, NULL, &out) == UI_RESULT_ERROR && !scanning);
    SDL_RemoveTimer(timer);
    paint_free();
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(canvas);
    SDL_Quit();
}
