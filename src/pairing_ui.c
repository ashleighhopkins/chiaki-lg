#include "pairing_ui.h"
#include "paint.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

enum { MAX_CONSOLES = 16, VISIBLE = 5 };
typedef enum { CHOOSE, ADDRESS, CONFIRM, CODE, LINKING, FAILED } Page;
typedef struct {
    Page page;
    PairingHost hosts[MAX_CONSOLES], selected;
    int count, focus;
    bool scanning, manual, replace;
    char address[16], pin[9];
    const char *error;
} PairUI;

static void clear_pin(PairUI *ui)
{
    volatile char *p = ui->pin;
    for (size_t i = 0; i < sizeof(ui->pin); ++i) p[i] = 0;
}

static bool ipv4(const char *s)
{
    struct in_addr addr;
    if (!s || inet_pton(AF_INET, s, &addr) != 1) return false;
    unsigned first = ntohl(addr.s_addr) >> 24;
    return first && first < 224 && first != 127;
}

static void change_page(PairUI *ui, Page page)
{
    clear_pin(ui);
    ui->page = page;
    ui->focus = 0;
    ui->error = NULL;
    if (page == CHOOSE) {
        ui->count = 0;
        ui->scanning = pairing_scan();
    } else if (ui->scanning || page == FAILED) {
        pairing_stop();
        ui->scanning = false;
    }
}

static void refresh(PairUI *ui)
{
    if (!ui->scanning) return;
    // Discovery order and IPs may change. Keep focus on the same console.
    bool manual = ui->count > 0 && ui->focus == ui->count;
    PairingHost previous = {0};
    if (ui->focus < ui->count) previous = ui->hosts[ui->focus];
    ui->count = pairing_hosts(ui->hosts, MAX_CONSOLES);
    ui->focus = manual || previous.mac[0] ? ui->count : 0;
    for (int i = 0; i < ui->count; ++i)
        if (!strcmp(ui->hosts[i].mac, previous.mac)) ui->focus = i;
}

static const char *display_name(const PairingHost *host)
{
    const char *name = host->name;
    // Some consoles return identifiers or addresses in the name field.
    if (!*name || !strcmp(name, host->host) || !strcasecmp(name, host->mac) ||
        strspn(name, "0123456789.:") == strlen(name) ||
        (strlen(name) == 12 && strspn(name, "0123456789abcdefABCDEF") == 12))
        return host->ps5 ? "PS5" : "PS4";
    return name;
}

static void draw_list(SDL_Renderer *r, const PairUI *ui)
{
    label(r, 160, 218, 720, 50, WHITE, "Choose your console");
    label(r, 160, 314, 730, 32, MUTED, "Turn on your console and connect it");
    label(r, 160, 361, 730, 32, MUTED, "to the same network as your TV.");
    label(r, 160, 488, 740, 30, LIME, ui->count ? "Select a console to continue" :
          ui->scanning ? "Looking for consoles..." : "Enter the console address manually");
    int first = ui->focus >= VISIBLE ? ui->focus - VISIBLE + 1 : 0;
    int limit = SDL_min(first + VISIBLE, ui->count);
    for (int i = first; i < limit; ++i) {
        const PairingHost *h = &ui->hosts[i];
        int y = 213 + (i - first) * 120;
        bool focus = i == ui->focus;
        if (focus) box(r, 934, y - 5, 830, 110, 24, LIME, 255);
        box(r, 939, y, 820, 100, 19, focus ? INK : TILE, 255);
        label(r, 970, y + 29, 492, 32, focus ? LIME : WHITE, display_name(h));
        label(r, 1470, y + 32, -260, 26, MUTED,
              h->standby ? "Rest mode" : (h->ps5 ? "PS5" : "PS4"));
    }
    if (ui->count > VISIBLE) {
        char pos[40];
        snprintf(pos, sizeof(pos), "%d - %d of %d consoles", first + 1, limit, ui->count);
        label(r, 939, 144, 820, 26, MUTED, pos);
    }
    button(r, 939, 213 + (limit - first) * 120, 820, 96, "Enter address manually", ui->focus == ui->count);
}

static void draw_entry(SDL_Renderer *r, const PairUI *ui)
{
    bool code = ui->page == CODE;
    bool ps5 = ui->selected.ps5;
    label(r, 160, 204, 830, 50, WHITE, code ? "Enter the 8-digit code" : "Console address");
    if (code) {
        label(r, 160, 315, 815, 32, MUTED, ps5 ? "On your PS5, open Settings > System." :
              "On your PS4, open Settings.");
        label(r, 160, 366, 815, 32, MUTED, ps5 ? "Select Remote Play > Link Device." :
              "Select Remote Play Connection Settings");
        if (!ps5) label(r, 160, 417, 815, 32, MUTED, "and then Add Device.");
        label(r, 160, 524, 800, 30, LIME, display_name(&ui->selected));
        int digits = (int)strlen(ui->pin);
        for (int i = 0; i < 8; ++i) {
            int x = 160 + i * 89 + (i >= 4 ? 28 : 0);
            box(r, x, 606, 74, 90, 16, PANEL, 255);
            if (i < digits) box(r, x + 24, 638, 26, 26, 13, LIME, 255);
            if (i == digits) box(r, x + 18, 678, 38, 4, 2, WHITE, 255);
        }
    } else {
        label(r, 160, 314, 800, 32, MUTED, "Find the IPv4 address on your console");
        label(r, 160, 365, 800, 32, MUTED, "under Settings > Network.");
        label(r, 160, 520, 815, 46, LIME, ui->address[0] ? ui->address : "Enter IPv4 address");
    }
    const char *keys[] = {"1","2","3","4","5","6","7","8","9",code ? "Clear" : ".","0","Delete"};
    for (int i = 0; i < 12; ++i)
        button(r, 1060 + i % 3 * 234, 212 + i / 3 * 124, 215, 104, keys[i], i == ui->focus);
    if (code)
        button(r, 1060, 714, 683, 96, "Pair console", ui->focus == 12);
    else {
        button(r, 1060, 714, 330, 96, "Use PS5", ui->focus == 12);
        button(r, 1412, 714, 331, 96, "Use PS4", ui->focus == 13);
    }
}

static void draw_pairing(SDL_Renderer *r, const PairUI *ui, const char *profile)
{
    background(r);
    label(r, 160, 92, 365, 29, LIME, "REMOTE PLAY");
    if (profile && *profile && strspn(profile, "0123456789") != strlen(profile))
        label(r, 530, 92, 1180, 29, MUTED, profile);
    if (ui->page == CHOOSE) draw_list(r, ui);
    else if (ui->page == ADDRESS || ui->page == CODE) draw_entry(r, ui);
    else {
        bool busy = ui->page == LINKING, failed = ui->page == FAILED;
        draw_console(r, ui->selected.ps5);
        label(r, 390, 241, 1320, 50, WHITE, busy ? "Pairing console..." : failed ?
              "Could not pair this console" : ui->replace ? "Pair this profile again?" : "Pair this console?");
        label(r, 390, 340, 1270, 38, LIME, display_name(&ui->selected));
        label(r, 390, 439, 1320, 32, MUTED, busy ? "Keep the console on while it connects." :
              failed ? "Check the account on your console and try a new code." :
              "Pairing replaces only this player’s existing link to this console.");
        if (!busy) {
            button(r, 390, 603, 588, 98, failed ? "Try a new code" : "Enter pairing code", ui->focus == 0);
            button(r, 1006, 603, 588, 98, "Choose another console", ui->focus == 1);
        }
    }
    if (ui->error) label(r, 160, 878, 1600, 29, 0xffb9a6, ui->error);
    label(r, 160, 958, 1520, 27, MUTED, ui->page == LINKING ? "Back   Cancel pairing" :
          ui->page == CHOOSE ? "OK   Select      Back   Cancel" : "OK   Select      Back   Go back");
}

static SDL_Keycode pair_key(const SDL_Event *event)
{
    if (event->type == SDL_KEYDOWN) {
        SDL_Keycode k = event->key.keysym.sym;
        if (event->key.repeat && k != SDLK_UP && k != SDLK_DOWN && k != SDLK_LEFT && k != SDLK_RIGHT)
            return SDLK_UNKNOWN;
        if (k == SDLK_KP_ENTER || k == SDLK_SPACE) return SDLK_RETURN;
        if (k == 1073742094 || k == 403) return SDLK_ESCAPE;
        if (k == SDLK_KP_0) return SDLK_0;
        if (k >= SDLK_KP_1 && k <= SDLK_KP_9) return SDLK_1 + k - SDLK_KP_1;
        if (k == SDLK_KP_PERIOD) return SDLK_PERIOD;
        return k;
    }
    if (event->type == SDL_CONTROLLERBUTTONDOWN) {
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: return SDLK_UP;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return SDLK_DOWN;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return SDLK_LEFT;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return SDLK_RIGHT;
        case SDL_CONTROLLER_BUTTON_A: return SDLK_RETURN;
        case SDL_CONTROLLER_BUTTON_B: return SDLK_ESCAPE;
        }
    }
    return SDLK_UNKNOWN;
}

static void entry_key(PairUI *ui, SDL_Keycode k, const char *account)
{
    bool code = ui->page == CODE;
    int f = ui->focus;
    if (k == SDLK_UP && f >= 3) ui->focus = f == 13 ? 11 : f - 3;
    if (k == SDLK_DOWN && f < 12) ui->focus = f < 9 ? f + 3 : (!code && f == 11 ? 13 : 12);
    if (k == SDLK_LEFT && (f == 13 || (f < 12 && f % 3))) ui->focus--;
    if (k == SDLK_RIGHT && ((!code && f == 12) || (f < 12 && f % 3 != 2))) ui->focus++;
    if (k == SDLK_RETURN && f >= 12) {
        if (!code) {
            if (!ipv4(ui->address)) { ui->error = "Enter a valid console IPv4 address."; return; }
            ui->selected = (PairingHost){ .ps5 = f == 12 };
            strcpy(ui->selected.host, ui->address);
            change_page(ui, CONFIRM);
        } else if (strlen(ui->pin) != 8) {
            ui->error = "Enter all eight digits.";
        } else {
            bool started = pairing_start(&ui->selected, account, ui->pin);
            change_page(ui, started ? LINKING : FAILED);
        }
        return;
    }
    if (k == SDLK_RETURN) {
        if (f == 9 && code) { clear_pin(ui); ui->error = NULL; return; }
        k = f < 9 ? SDLK_1 + f : f == 10 ? SDLK_0 : f == 9 ? SDLK_PERIOD : SDLK_BACKSPACE;
    }
    char *text = code ? ui->pin : ui->address;
    size_t n = strlen(text);
    if (k == SDLK_BACKSPACE && n) text[n - 1] = 0;
    else if (((k >= SDLK_0 && k <= SDLK_9) || (!code && k == SDLK_PERIOD)) && n < (code ? 8u : 15u)) {
        text[n++] = (char)k;
        text[n] = 0;
        if (code && n == 8) ui->focus = 12;
    } else return;
    ui->error = NULL;
}

// False cancels the whole flow. Every other Back action stays in setup.
static bool pair_action(PairUI *ui, SDL_Keycode k, const char *account)
{
    if (k == SDLK_ESCAPE) {
        if (ui->page == CHOOSE) return false;
        if (ui->page == LINKING) pairing_stop();
        change_page(ui, ui->page == CODE || ui->page == LINKING ? CONFIRM :
                    ui->page == CONFIRM && ui->manual ? ADDRESS : CHOOSE);
    } else if (ui->page == CHOOSE) {
        if (k == SDLK_UP || k == SDLK_DOWN) ui->error = NULL;
        if (k == SDLK_UP && ui->focus) ui->focus--;
        if (k == SDLK_DOWN && ui->focus < ui->count) ui->focus++;
        if (k == SDLK_RETURN) {
            ui->manual = ui->focus == ui->count;
            if (!ui->manual) {
                ui->selected = ui->hosts[ui->focus];
                if (ui->selected.standby) {
                    ui->error = "Turn on the console, then select it again.";
                    return true;
                }
            }
            change_page(ui, ui->manual ? ADDRESS : CONFIRM);
        }
    } else if (ui->page == CONFIRM || ui->page == FAILED) {
        if (k == SDLK_LEFT || k == SDLK_UP) ui->focus = 0;
        if (k == SDLK_RIGHT || k == SDLK_DOWN) ui->focus = 1;
        if (k == SDLK_RETURN) change_page(ui, ui->focus ? CHOOSE : CODE);
    } else if (ui->page == ADDRESS || ui->page == CODE) {
        entry_key(ui, k, account);
    }
    return true;
}

UIResult ui_pair_console(SDL_Renderer *r, const char *account_b64, const char *initial_host,
                         const char *profile_label, PairingResult *out)
{
    if (!r || !out || !account_b64 || !*account_b64) return UI_RESULT_ERROR;
    PairUI ui = {.replace = initial_host && *initial_host};
    if (ipv4(initial_host)) snprintf(ui.address, sizeof(ui.address), "%s", initial_host);
    change_page(&ui, CHOOSE);
    UIResult result = UI_RESULT_ERROR;
    for (;;) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT ||
                (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE)) goto done;
            if (!pair_action(&ui, pair_key(&event), account_b64)) {
                result = UI_RESULT_QUIT;
                goto done;
            }
        }
        if (ui.page == LINKING) {
            PairingState status = pairing_poll(out);
            if (status == PAIRING_SUCCESS) { result = UI_RESULT_CONNECT; break; }
            if (status != PAIRING_BUSY) change_page(&ui, FAILED);
        }
        refresh(&ui);
        draw_pairing(r, &ui, profile_label && strcmp(profile_label, account_b64) ? profile_label : NULL);
        SDL_RenderPresent(r);
        SDL_Delay(30);
    }
done:
    clear_pin(&ui);
    pairing_stop();
    return result;
}
