// Offline test. Compile with dead code stripping, ds5_out.c and libchiaki
// controller.c. No input_init, devices, network connections or SDL window.
#include "../src/input.c"
#include <assert.h>

static ChiakiSession session;
static ChiakiControllerState last[4];
static unsigned sends[4];
static SDL_Event menu_event;

void app_log(const char *fmt, ...) { (void)fmt; }
bool ds5_haptics_recent(Ds5Haptics *h, unsigned ms) { (void)h; (void)ms; return false; }
void ds5_haptics_stop(Ds5Haptics *h) { (void)h; }
int SDL_PushEvent(SDL_Event *e) { menu_event = *e; return 1; }

ChiakiErrorCode chiaki_session_set_controller_state(ChiakiSession *s, ChiakiControllerState *st)
{
    assert(s == &session);
    sends[0]++;
    last[0] = *st;
    return CHIAKI_ERR_SUCCESS;
}

#ifdef CHIAKI_ENABLE_COUCH
ChiakiErrorCode chiaki_session_set_couch_state(ChiakiSession *s, uint8_t pad, ChiakiControllerState *st)
{
    assert(s == &session && pad >= 1 && pad <= 3);
    sends[pad]++;
    last[pad] = *st;
    return CHIAKI_ERR_SUCCESS;
}
#endif

static void check_feedback(InputContext *ctx)
{
    int pipes[2][2];
    input_set_tuning(ctx, 50, true, 0, 25, false);
    for (int i = 0; i < 2; ++i) {
        assert(!pipe(pipes[i]));
        assert(fcntl(pipes[i][0], F_SETFL, O_NONBLOCK) == 0);
        ctx->pads[i].hid_fd = pipes[i][1];
        ctx->pads[i].ds5_enhanced = true;
    }
    uint8_t rep[DS5_BT_REPORT_SIZE];
    input_set_rumble(ctx, 200, 100);
    assert(read(pipes[0][0], rep, sizeof(rep)) == sizeof(rep));
    assert(rep[3 + DS5_MOTOR_LEFT] == 100 && rep[3 + DS5_MOTOR_RIGHT] == 50);
#ifdef CHIAKI_ENABLE_COUCH
    assert(read(pipes[1][0], rep, sizeof(rep)) < 0 && errno == EAGAIN);
    input_seat_lightbar(ctx, 1, 200, 100, 0);
    assert(read(pipes[1][0], rep, sizeof(rep)) == sizeof(rep));
    assert(rep[3 + DS5_LED_RED] == 50 && rep[3 + DS5_LED_RED + 1] == 25);
    assert(read(pipes[0][0], rep, sizeof(rep)) < 0 && errno == EAGAIN);
#else
    assert(read(pipes[1][0], rep, sizeof(rep)) == sizeof(rep));
#endif
    uint8_t params[10] = {0};
    input_set_triggers(ctx, 1, params, 2, params);
    assert(read(pipes[0][0], rep, sizeof(rep)) == sizeof(rep));
    assert(rep[3 + DS5_TRIGGER_LEFT] == 1 && rep[3 + DS5_TRIGGER_RIGHT] == 2);
    input_set_tuning(ctx, 50, false, 0, 25, false);
    assert(read(pipes[0][0], rep, sizeof(rep)) == sizeof(rep));
    assert(rep[3 + DS5_TRIGGER_LEFT] == DS5_TRIGGER_MODE_OFF);
    input_set_triggers(ctx, 1, params, 2, params);
    assert(read(pipes[0][0], rep, sizeof(rep)) < 0 && errno == EAGAIN);
#ifdef CHIAKI_ENABLE_COUCH
    assert(input_set_seat_session(ctx, 1, NULL));
    while (read(pipes[1][0], rep, sizeof(rep)) > 0) {}
    input_seat_rumble(ctx, 1, 200, 100);
    input_seat_lightbar(ctx, 1, 255, 255, 255);
    input_seat_player_index(ctx, 1, 1);
    assert(read(pipes[1][0], rep, sizeof(rep)) < 0 && errno == EAGAIN);
    assert(input_set_seat_session(ctx, 1, &session));
#endif
    for (int i = 0; i < 2; ++i) {
        ctx->pads[i].hid_fd = -1;
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
}

int main(void)
{
    InputContext c = { .vibration = 100, .brightness = 100, .triggers = true, .num_pads = 4 };
    pthread_mutex_init(&c.state_mutex, NULL);
    pthread_mutex_init(&c.out_mutex, NULL);
    for (int i = 0; i < 4; ++i) {
        chiaki_controller_state_set_idle(&c.seats[i].state);
        c.pads[i] = (GamepadDev){ .seat = i, .kind = DEV_PAD, .fd = 100+i, .hid_fd = -1 };
    }
    assert(!input_seat_available(&c, -1) && !input_seat_available(&c, 4));
    input_set_session(&c, &session);
    assert(sends[0] == 1 && !last[0].buttons);
    c.seats[1].state.buttons = CHIAKI_CONTROLLER_BUTTON_MOON;
#ifdef CHIAKI_ENABLE_COUCH
    for (int i = 1; i < 4; ++i) {
        assert(input_seat_available(&c, i));
        assert(input_set_seat_session(&c, i, &session));
        assert(sends[i] == 1 && !last[i].buttons);
    }
    publish_locked(&c, 1);
    assert(!last[1].buttons);
    c.seats[1].state.buttons = 0;
    publish_locked(&c, 1);
    c.seats[1].state.buttons = CHIAKI_CONTROLLER_BUTTON_MOON;
    publish_locked(&c, 1);
    assert(last[1].buttons && !last[0].buttons && !last[2].buttons && !last[3].buttons);
#else
    assert(!input_set_seat_session(&c, 1, &session));
    publish_locked(&c, 1);
    assert(last[0].buttons == CHIAKI_CONTROLLER_BUTTON_MOON && !sends[1]);
#endif
    input_set_paused(&c, true);
    assert(!last[0].buttons && !last[1].buttons);
    unsigned before[4];
    memcpy(before, sends, sizeof(sends));
    c.seats[0].state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
    c.seats[0].state.l2_state = 42;
    c.seats[0].state.right_x = -32000;
    c.seats[0].state.touches[0].id = 0;
    menu_keys_check(&c);
    assert(menu_event.key.windowID == INPUT_MENU_WINDOW && menu_event.key.keysym.sym == SDLK_RETURN);
    for (int i = 0; i < 4; ++i) publish_locked(&c, i);
    assert(!memcmp(before, sends, sizeof(sends)));
    input_set_paused(&c, false);
    input_handle_event(&menu_event, &c, &session);
    assert(!memcmp(before, sends, sizeof(sends)));
    publish_locked(&c, 0);
    assert(!last[0].buttons && !last[0].l2_state && !last[0].right_x && last[0].touches[0].id < 0);
    chiaki_controller_state_set_idle(&c.seats[0].state);
    publish_locked(&c, 0);
    c.seats[0].state.buttons = CHIAKI_CONTROLLER_BUTTON_CROSS;
    c.seats[0].state.left_x = 2000;
    publish_locked(&c, 0);
    assert(last[0].buttons == CHIAKI_CONTROLLER_BUTTON_CROSS && last[0].left_x == 2000);
    input_set_tuning(&c, -1, false, 10, 150, false);
    assert(!last[0].left_x && !c.triggers && !c.vibration && c.brightness == 100);
    c.seats[0].state.left_x = 15000;
    publish_locked(&c, 0);
    assert(last[0].left_x == 15000);
    c.seats[0].state.buttons = 0;
    c.seats[0].state.touches[0].id = 7;
    c.seats[0].state.touches[1].id = 8;
    publish_locked(&c, 0);
    assert(!last[0].buttons && last[0].touches[0].id == 7);
    input_set_tuning(&c, 0, false, 10, 100, true);
    assert(!last[0].buttons && last[0].touches[0].id < 0 && last[0].touches[1].id < 0);
    c.seats[0].state.buttons = CHIAKI_CONTROLLER_BUTTON_TOUCHPAD;
    publish_locked(&c, 0);
    assert(last[0].buttons == CHIAKI_CONTROLLER_BUTTON_TOUCHPAD && last[0].touches[0].id < 0);
    c.seats[0].state.buttons = 0;
    publish_locked(&c, 0);
    assert(!last[0].buttons && c.seats[0].state.touches[1].id == 8);
    chiaki_controller_state_set_idle(&c.seats[0].state);
    check_feedback(&c);
#ifdef CHIAKI_ENABLE_COUCH
    assert(input_set_seat_session(&c, 1, NULL));
    unsigned detached = sends[1];
    publish_locked(&c, 1);
    assert(!last[1].buttons && detached == sends[1]);
    c.pads[1] = c.pads[3];
    c.num_pads--;
    assert(!input_seat_available(&c, 1) && input_seat_available(&c, 3));
    c.seats[3].state.buttons = CHIAKI_CONTROLLER_BUTTON_PS;
    publish_locked(&c, c.pads[1].seat);
    assert(last[3].buttons == CHIAKI_CONTROLLER_BUTTON_PS);
#endif
    input_set_session(&c, NULL);
    for (int i = 0; i < 4; ++i) assert(!c.seats[i].session && !last[i].buttons);
    pthread_mutex_destroy(&c.state_mutex);
    pthread_mutex_destroy(&c.out_mutex);
}
