#include "players.h"
#include "paint.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct InputContext {
    bool ready[4];
    ChiakiSession *seat[4];
};

static ChiakiSession session;
static InputContext input = {.ready = {true, true, true, true}};
static Couch couch;
static Players players;
static unsigned connections, joins, pins;
static SDL_Surface *surface;
static SDL_Renderer *renderer;

bool input_seat_available(InputContext *ctx, int seat)
{
    assert(ctx == &input && seat >= 1 && seat <= 3);
    return ctx->ready[seat];
}

bool input_set_seat_session(InputContext *ctx, int seat, ChiakiSession *s)
{
    assert(ctx == &input && seat >= 1 && seat <= 3);
    if (s) assert(s == &session && ctx->ready[seat] && (connections & (1 << seat)));
    ctx->seat[seat] = s;
    return true;
}

uint64_t chiaki_time_now_monotonic_us(void) { return 0; }

ChiakiErrorCode chiaki_ctrl_send_message(ChiakiCtrl *ctrl, uint16_t type,
                                          const uint8_t *data, size_t n)
{
    assert(ctrl == &session.ctrl);
    if (type == 0x68) {
        assert(n == 16 && data[8] && data[8] < 4);
        ++joins;
    } else if (type == 0x8064) {
        assert(n == 8 && data[0] == 1 && !memcmp(data + 1, "1034", 4));
        ++pins;
    } else assert(type == 9 && n == 1);
    return CHIAKI_ERR_SUCCESS;
}

ChiakiErrorCode chiaki_session_couch_connection(ChiakiSession *s, uint8_t pad, bool connected)
{
    assert(s == &session && pad > 0 && pad < 4);
    if (connected) connections |= 1 << pad;
    else connections &= ~(1 << pad);
    return CHIAKI_ERR_SUCCESS;
}

static void notify(unsigned pad, unsigned type, unsigned result)
{
    ChiakiEvent e = {.type = CHIAKI_EVENT_COUCH, .couch = {type, pad, result}};
    couch_event(&couch, &e);
    players_tick(&players);
}

static void key(SDL_Keycode code)
{
    assert(!players_key(&players, code, false));
    players_tick(&players);
}

static void render(const char *file)
{
    SDL_SetRenderDrawColor(renderer, 50, 80, 110, 255);
    SDL_RenderClear(renderer);
    players_render(renderer, &players);
    SDL_RenderPresent(renderer);
    if (getenv("PLAYERS_PREVIEW")) assert(!SDL_SaveBMP(surface, file));
}

static void no_pin(void)
{
    assert(!players.pin_pad && !players.entered);
    for (int i = 0; i < 5; ++i) assert(!players.digits[i]);
}

int main(void)
{
    AppProfile profiles[] = {
        {.name="Casey", .psn_account_id_b64="AQAAAAAAAAA="},
        {.name="Duplicate host", .psn_account_id_b64="AQAAAAAAAAA="},
        {.name="Morgan", .psn_account_id_b64="AgAAAAAAAAA="},
        {.name="Duplicate guest", .psn_account_id_b64="AgAAAAAAAAA="},
        {.name="Invalid", .psn_account_id_b64="bad"},
        {.name="Robin", .psn_account_id_b64="AwAAAAAAAAA="},
        {.name="Sam", .psn_account_id_b64="BAAAAAAAAAA="},
    };
    AppConfig cfg = {.ps5=true, .profiles=profiles, .profile_count=7};
    session.connect_info.ps5 = true;
    surface = SDL_CreateRGBSurfaceWithFormat(0, 1920, 1080, 32, SDL_PIXELFORMAT_ARGB8888);
    assert(surface);
    renderer = SDL_CreateSoftwareRenderer(surface);
    assert(renderer);
    couch_init(&couch, &session, (uint8_t[8]){1});
    players_init(&players, &couch, &input, &cfg);
    assert(players.profile[1] == 2 && players.profile[2] == 5 && players.profile[3] == 6);
    key(SDLK_RIGHT);
    assert(players.profile[1] == 5 && players.profile[2] == 2);
    key(SDLK_LEFT);
    assert(players.profile[1] == 2 && players.profile[2] == 5);
    assert(players_pointer(&players,1220,455,true)==SDLK_RETURN && players.row==1);
    assert(players_pointer(&players,400,455,true)==SDLK_UNKNOWN);
    key(SDLK_RETURN);
    assert(joins == 1 && !input.seat[1]);
    assert(players_resume(&players) && !players_resume(&players));
    assert(couch_status(&couch,1)==COUCH_JOINING);
    notify(1, 0x8068, 6);
    assert(strstr(players_status_text(&players, 1), "playtime"));
    key(SDLK_DOWN);
    key(SDLK_LEFT);
    assert(players.profile[1] == 5 && couch_status(&couch, 1) == COUCH_EMPTY);
    key(SDLK_RIGHT);
    key(SDLK_UP);
    assert(players.profile[1] == 2);
    key(SDLK_RETURN);
    notify(1, 0x8068, 2);
    assert(!strcmp(players_status_text(&players, 1), "Join declined by console"));
    key(SDLK_RETURN);
    notify(1, 0x64, 0);
    key(SDLK_RETURN);
    assert(!players_key(&players, SDLK_RETURN, true));
    assert(players.entered == 1);
    key(SDLK_KP_0);
    key(SDLK_2);
    key(SDLK_BACKSPACE);
    render("build-webos/players-pin.bmp");
    key(SDLK_3);
    key(SDLK_4);
    no_pin();
    assert(pins == 1 && !input.seat[1] && players_resume(&players));
    notify(1, 0x8068, 3);
    key(SDLK_1);
    key(SDLK_ESCAPE);
    no_pin();
    assert(couch_status(&couch, 1) == COUCH_EMPTY);
    key(SDLK_RETURN);
    notify(1, 0x8068, 0);
    assert(input.seat[1] == &session);
    key(SDLK_DOWN);
    for (int i = 0; i < 8; ++i) {
        key(SDLK_RIGHT);
        assert(players.profile[2] == 5 || players.profile[2] == 6);
    }
    input.ready[3] = false;
    players_tick(&players);
    render("build-webos/players.bmp");
    key(SDLK_RETURN);
    notify(2, 0x64, 0);
    key(SDLK_5);
    players_close(&players);
    no_pin();
    assert(couch_status(&couch, 2) == COUCH_EMPTY && input.seat[1] == &session);
    notify(2, 0x8068, 0);
    assert(!input.seat[2]);
    key(SDLK_DOWN);
    unsigned before = joins;
    key(SDLK_RETURN);
    assert(joins == before);
    input.ready[1] = false;
    players_tick(&players);
    assert(!input.seat[1] && !connections && players.lost[1]);
    input.ready[1] = true;
    players_tick(&players);
    assert(joins == before && !input.seat[1]);
    key(SDLK_UP);
    key(SDLK_UP);
    key(SDLK_RETURN);
    notify(1, 0x8068, 0);
    assert(input.seat[1] == &session);
    notify(1, 0xa, 0);
    assert(!input.seat[1]);
    key(SDLK_RETURN);
    notify(1, 0x8068, 0);
    assert(players_key(&players, SDLK_ESCAPE, false));
    assert(input.seat[1] == &session);
    players_fini(&players);
    assert(!input.seat[1] && !connections && !cfg.profile);
    cfg.profile_count = 2;
    players_init(&players, &couch, &input, &cfg);
    assert(players.profile[1] == -1);
    before = joins;
    key(SDLK_RETURN);
    assert(joins == before);
    players_fini(&players);
    couch_fini(&couch);
    paint_free();
    SDL_DestroyRenderer(renderer);
    SDL_FreeSurface(surface);
    puts("Players profile selection, masked passcode, cancellation, detach and rejoin passed");
}
