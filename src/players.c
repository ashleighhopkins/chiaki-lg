#include "players.h"
#include "paint.h"
#include <chiaki/base64.h>
#include <stdio.h>
#include <string.h>

static bool pin_needed(CouchStatus status)
{
    return status == COUCH_PASSCODE || status == COUCH_RETRY;
}

static bool pending(CouchStatus status)
{
    return status == COUCH_JOINING || pin_needed(status);
}

static void clear_pin(Players *p)
{
    for (size_t i = 0; i < sizeof(p->digits); i++)
        ((volatile char *)p->digits)[i] = 0;
    p->entered = p->focus = p->pin_pad = 0;
}

static bool account(const AppConfig *cfg, int i, uint8_t id[8])
{
    if (!cfg->profiles || i < 0 || i >= cfg->profile_count)
        return false;
    const char *b64 = cfg->profiles[i].psn_account_id_b64;
    if (!b64 || strlen(b64) != 12 || b64[11] != '=' ||
        strspn(b64, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") != 11)
        return false;
    size_t n = 8;
    return !chiaki_base64_decode(b64, 12, id, &n) && n == 8 && memcmp(id, (uint8_t[8]){0}, 8);
}

// Compare decoded identities, since two saved profiles can refer to one PSN user.
static bool selectable(const Players *p, int index)
{
    uint8_t id[8], host[8];
    if (index == p->cfg->profile || !account(p->cfg, index, id))
        return false;
    if (account(p->cfg, p->cfg->profile, host) && !memcmp(host, id, 8))
        return false;
    for (int i = 0; i < index; ++i)
        if (account(p->cfg, i, host) && !memcmp(host, id, 8))
            return false;
    for (int i = 0; i < 4; ++i)
        if (!memcmp(p->couch->seats[i].account, id, 8))
            return false;
    return true;
}

// A previous refusal belongs to the profile that requested the seat.
static void suggest(Players *p, int pad, int index)
{
    if (index != p->profile[pad] && couch_status(p->couch, pad) == COUCH_REFUSED)
        couch_leave(p->couch, pad);
    p->profile[pad] = index;
}

static void choose(Players *p, int pad, int step, bool manual)
{
    int n = p->cfg->profile_count, index = p->profile[pad];
    for (int i = 0; i < n; ++i) {
        index = (index + step + n) % n;
        if (!selectable(p, index))
            continue;
        int other = 0;
        for (int j = 1; j <= 3; ++j)
            if (j != pad && p->available[j] && p->profile[j] == index)
                other = j;
        // A manual choice may swap suggestions, never an active or joining account.
        if (other && !manual)
            continue;
        if (other)
            suggest(p, other, p->profile[pad]);
        suggest(p, pad, index);
        return;
    }
    suggest(p, pad, -1);
}

static void detach(Players *p, int pad)
{
    if (p->attached[pad])
        input_set_seat_session(p->input, pad, NULL);
    p->attached[pad] = false;
    if (p->pin_pad == pad)
        clear_pin(p);
    couch_leave(p->couch, pad);
}

void players_tick(Players *p)
{
    couch_tick(p->couch);
    for (int pad = 1; pad <= 3; ++pad) {
        CouchStatus status = couch_status(p->couch, pad);
        p->available[pad] = input_seat_available(p->input, pad);
        if (p->pin_pad == pad && !pin_needed(status))
            clear_pin(p);
        if (status != COUCH_ACTIVE && p->attached[pad]) {
            input_set_seat_session(p->input, pad, NULL);
            p->attached[pad] = false;
        }
        if (!p->available[pad] && (pending(status) || status == COUCH_ACTIVE)) {
            detach(p, pad);
            p->lost[pad] = true;
        } else if (status == COUCH_ACTIVE && !p->attached[pad]) {
            p->attached[pad] = input_set_seat_session(p->input, pad, p->couch->session);
            if (!p->attached[pad]) {
                detach(p, pad);
                p->lost[pad] = true;
            }
        } else if (pin_needed(status) && !p->pin_pad) {
            p->pin_pad = p->row = pad;
        }
    }
    for (int pad = 1; pad <= 3; ++pad) {
        CouchStatus status = couch_status(p->couch, pad);
        if (!p->available[pad] || pending(status) || status == COUCH_ACTIVE)
            continue;
        bool conflict = false;
        for (int j = 1; j < pad; ++j)
            if (p->available[j] && p->profile[j] == p->profile[pad])
                conflict = true;
        if (conflict || !selectable(p, p->profile[pad]))
            choose(p, pad, 1, false);
    }
}

void players_init(Players *p, Couch *couch, InputContext *input, const AppConfig *cfg)
{
    *p = (Players){.couch = couch, .input = input, .cfg = cfg, .row = 1};
    p->profile[0] = cfg->profile;
    for (int pad = 1; pad <= 3; ++pad)
        p->profile[pad] = -1;
    players_tick(p);
}

void players_close(Players *p)
{
    clear_pin(p);
    p->resume = false;
    for (int pad = 1; pad <= 3; ++pad)
        if (pending(couch_status(p->couch, pad)))
            detach(p, pad);
}

void players_fini(Players *p)
{
    if (!p->couch)
        return;
    clear_pin(p);
    for (int pad = 1; pad <= 3; ++pad)
        detach(p, pad);
    *p = (Players){0};
}

static void pin_key(Players *p, SDL_Keycode key, bool ok, bool back)
{
    int digit = -1;
    if (back || (ok && p->focus == 11)) {
        detach(p, p->pin_pad);
        return;
    }
    if (key == SDLK_LEFT && p->focus % 3)
        --p->focus;
    if (key == SDLK_RIGHT && p->focus % 3 < 2)
        ++p->focus;
    if (key == SDLK_UP && p->focus >= 3)
        p->focus -= 3;
    if (key == SDLK_DOWN && p->focus < 9)
        p->focus += 3;
    if (key == SDLK_BACKSPACE || (ok && p->focus == 9)) {
        if (p->entered)
            p->digits[--p->entered] = 0;
    }
    if (key >= SDLK_0 && key <= SDLK_9)
        digit = key - SDLK_0;
    else if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
        digit = key - SDLK_KP_1 + 1;
    else if (key == SDLK_KP_0)
        digit = 0;
    else if (ok && p->focus < 9)
        digit = p->focus + 1;
    else if (ok && p->focus == 10)
        digit = 0;
    if (digit < 0)
        return;
    p->digits[p->entered++] = '0' + digit;
    if (p->entered == 4) {
        p->resume = couch_passcode(p->couch, p->pin_pad, p->digits);
        clear_pin(p);
    }
}

bool players_key(Players *p, SDL_Keycode key, bool repeat)
{
    bool ok = key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE;
    bool back = key == SDLK_ESCAPE || key == 1073742094 || key == 403 || key == 1073742093;
    if (repeat && key != SDLK_LEFT && key != SDLK_RIGHT && key != SDLK_UP && key != SDLK_DOWN)
        return false;
    if (p->pin_pad) {
        pin_key(p, key, ok, back);
        return false;
    }
    if (back) {
        players_close(p);
        return true;
    }
    if (key == SDLK_UP && p->row > 1)
        --p->row;
    if (key == SDLK_DOWN && p->row < 3)
        ++p->row;
    int pad = p->row;
    CouchStatus status = couch_status(p->couch, pad);
    if (pending(status) || status == COUCH_ACTIVE) {
        if (ok)
            detach(p, pad);
    } else if (p->available[pad] && (key == SDLK_LEFT || key == SDLK_RIGHT)) {
        couch_leave(p->couch, pad);
        choose(p, pad, key == SDLK_RIGHT ? 1 : -1, true);
    } else if (ok && p->available[pad] && selectable(p, p->profile[pad])) {
        uint8_t id[8];
        if (account(p->cfg, p->profile[pad], id) && couch_join(p->couch, pad, id)) {
            p->lost[pad] = false;
            p->resume = true;
        }
    }
    return false;
}

bool players_resume(Players *p)
{
    bool resume = p->resume;
    p->resume = false;
    return resume;
}

static const char *name(const Players *p, int pad, char fallback[32])
{
    int index = p->profile[pad];
    if (!p->cfg->profiles || index < 0 || index >= p->cfg->profile_count)
        return pad ? "Not assigned" : "Host";
    const char *s = p->cfg->profiles[index].name;
    if (s && *s)
        return s;
    snprintf(fallback, 32, "Profile %d", index + 1);
    return fallback;
}

static const char *action(const Players *p, int pad)
{
    if (!p->available[pad])
        return p->lost[pad] ? "Reconnect controller" : "Connect controller";
    switch (couch_status(p->couch, pad)) {
    case COUCH_ACTIVE:
        return "OK   Leave";
    case COUCH_JOINING:
        return "Joining…   OK   Cancel";
    case COUCH_DROPPED:
        return "Removed   OK   Rejoin";
    case COUCH_REFUSED:
        return "Declined   OK   Retry";
    case COUCH_TIMEOUT:
        return "Timed out   OK   Retry";
    case COUCH_UNKNOWN_ACCOUNT:
        return "Unknown PS5 user";
    case COUCH_FAILED:
        return "Failed   OK   Retry";
    default:
        break;
    }
    if (p->profile[pad] < 0)
        return "No profile available";
    return p->lost[pad] ? "OK   Rejoin" : "OK   Join";
}

static void render_pin(SDL_Renderer *r, const Players *p)
{
    static const char *keys[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "Delete", "0", "Cancel"};
    char fallback[32];
    box(r, 568, 96, 784, 888, 36, INK, 250);
    label(r, 622, 155, -676, 43, WHITE, "PS5 login passcode");
    label(r, 622, 226, -676, 33, LIME, name(p, p->pin_pad, fallback));
    label(r, 622, 289, -676, 25, MUTED,
          couch_status(p->couch, p->pin_pad) == COUCH_RETRY
              ? "Incorrect passcode. Try again."
              : "Enter four digits with the remote or keypad.");
    for (int i = 0; i < 4; ++i)
        box(r, 872 + i * 50, 369, 26, 26, 13, i < p->entered ? LIME : TILE, 255);
    for (int i = 0; i < 12; ++i)
        button(r, 648 + i % 3 * 214, 456 + i / 3 * 108, 196, 90, keys[i], p->focus == i);
    label(r, 622, 910, -676, 24, MUTED, "Back   Cancel join");
}

void players_render(SDL_Renderer *r, const Players *p)
{
    box(r, 0, 0, 1920, 1080, 0, 0x030a14, 106);
    if (p->pin_pad) {
        render_pin(r, p);
        return;
    }
    char fallback[32];
    box(r, 362, 115, 1196, 850, 36, INK, 247);
    label(r, 436, 174, 464, 45, WHITE, "Local players");
    label(r, 436, 256, 1048, 27, MUTED, "Each controller needs a different user on this PS5.");
    label(r, 462, 345, 176, 27, MUTED, "Player 1");
    label(r, 660, 340, 472, 32, WHITE, name(p, 0, fallback));
    label(r, 1150, 345, 290, 27, LIME, "Host");
    for (int pad = 1; pad <= 3; ++pad) {
        int y = 418 + 121 * (pad - 1);
        bool focus = p->row == pad;
        int color = p->available[pad] ? WHITE : MUTED;
        char player[24];
        snprintf(player, sizeof(player), "Player %d", pad + 1);
        if (focus)
            box(r, 431, y - 5, 1058, 109, 24, LIME, 255);
        box(r, 436, y, 1048, 99, 20, focus ? INK : PANEL, 255);
        label(r, 462, y + 31, 171, 27, focus ? LIME : MUTED, player);
        label(r, 660, y + 27, 459, 32, color,
              p->available[pad] || p->lost[pad] ? name(p, pad, fallback) : "Not connected");
        label(r, 1150, y + 31, 312, 26, p->attached[pad] ? LIME : color, action(p, pad));
    }
    int pad = p->row;
    const char *hint = "← →   Profile      OK   Join and resume game      Back   Return";
    if (p->attached[pad])
        hint = "OK   Leave this player       Back   Return";
    else if (pending(couch_status(p->couch, pad)))
        hint = "OK   Cancel join       Back   Cancel and return";
    else if (!p->available[pad])
        hint = "Connect another controller to the TV, then press OK to join.";
    else if (p->profile[pad] < 0)
        hint = "← →   Choose a free profile or add another PS5 user from Home.";
    else if (couch_status(p->couch, pad) == COUCH_UNKNOWN_ACCOUNT)
        hint = "Choose another profile or sign in to this account on the PS5.";
    else if (couch_status(p->couch, pad) == COUCH_REFUSED)
        hint = players_status_text(p, pad);
    label(r, 436, 834, 1048, 27, MUTED, hint);
}

SDL_Keycode players_pointer(Players *p, int x, int y, bool click)
{
    if (p->pin_pad) {
        x -= 648;
        y -= 456;
        if (x < 0 || x >= 624 || y < 0 || y >= 432 || x % 214 >= 196 || y % 108 >= 90)
            return SDLK_UNKNOWN;
        p->focus = y / 108 * 3 + x / 214;
        return click ? SDLK_RETURN : SDLK_UNKNOWN;
    }
    if (x < 436 || x >= 1484 || y < 418 || y >= 781 || (y - 418) % 121 >= 99)
        return SDLK_UNKNOWN;
    p->row = (y - 418) / 121 + 1;
    if (!click)
        return SDLK_UNKNOWN;
    if (x >= 660 && x < 1132 && !p->attached[p->row] && !pending(couch_status(p->couch, p->row)))
        return x < 896 ? SDLK_LEFT : SDLK_RIGHT;
    return SDLK_RETURN;
}

const char *players_status_text(const Players *p, unsigned pad)
{
    switch (couch_status(p->couch, pad)) {
    case COUCH_EMPTY:
        return "Disconnected";
    case COUCH_JOINING:
        return "Joining… Check the PS5 screen";
    case COUCH_PASSCODE:
        return "Passcode required";
    case COUCH_RETRY:
        return "Try the passcode again";
    case COUCH_ACTIVE:
        return "Joined • Return to the game";
    case COUCH_REFUSED:
        // Playtime limits can trigger 6, but the console gives no specific cause.
        if (p->couch->seats[pad].refusal_code == 6)
            return "Declined (6) • Check playtime limits";
        return "Join declined by console";
    case COUCH_UNKNOWN_ACCOUNT:
        return "Profile missing on console";
    case COUCH_TIMEOUT:
        return "No response from console";
    case COUCH_DROPPED:
        return "Removed by console";
    default:
        return "Could not attach controller";
    }
}
