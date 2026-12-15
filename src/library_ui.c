#include "library_ui.h"
#include "paint.h"
#include <stdio.h>
#include <string.h>

enum { COLUMNS = 6, SEARCH = -1, KEY_COLUMNS = 9, SPACE = 36, ERASE, CLEAR, APPLY };
static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

static void keyboard(SDL_Renderer *r, const char *query, int key)
{
    box(r, 0, 0, 1920, 1080, 0, 0x03090f, 198);
    box(r, 347, 120, 1226, 840, 38, PANEL, 255);
    label(r, 416, 172, 1078, 44, WHITE, "Search installed games");
    box(r, 416, 265, 1088, 84, 18, INK, 255);
    label(r, 444, 284, 1032, 34, *query ? WHITE : MUTED, *query ? query : "Enter a game title");
    for (int i = 0; i < SPACE; i++) {
        char ch[2] = {alphabet[i], 0};
        button(r, 416 + (i % KEY_COLUMNS) * 123, 390 + (i / KEY_COLUMNS) * 92, 104, 72, ch, key == i);
    }
    const char *actions[] = {"Space", "Delete", "Clear", "Search"};
    for (int i = 0; i < 4; i++)
        button(r, 416 + i * 277, 774, 257, 74, actions[i], key == SPACE + i);
    label(r, 416, 876, 1088, 25, MUTED, "OK   Select        Back   Cancel");
}

static void draw_tile(SDL_Renderer *r, const Game *game, int i, bool focused)
{
    int x = 104 + i % COLUMNS * 290, y = 202 + i / COLUMNS * 342;
    if (focused) box(r, x - 7, y - 7, 276, 276, 25, LIME, 255);
    box(r, x, y, 262, 262, 18, INK, 255);
    if (game->cover)
        fit_texture(r, game->cover, x, y, 262, 262);
    else {
        // Stable initials while artwork loads or when the cover is missing.
        static const int colors[] = {0x29496b, 0x2f5b57, 0x635035, 0x533e64, 0x703e47, 0x364167};
        Uint32 hash = 0;
        for (const unsigned char *p = (const unsigned char *)game->title; *p; ++p)
            hash = hash * 31 + *p;
        box(r, x + 4, y + 4, 254, 254, 15, colors[hash % SDL_arraysize(colors)], 255);
        box(r, x + 47, y + 47, 168, 168, 84, INK, 65);
        char initial[3] = {0};
        int used = 0;
        for (const char *p = game->title; *p && used < 2; ++p)
            if ((p == game->title || p[-1] == ' ') && SDL_isalnum((unsigned char)*p))
                initial[used++] = (char)SDL_toupper(*p);
        label(r, x + 12, y + 84, -238, 72, WHITE, used ? initial : "▶");
    }
    label(r, x, y + 278, 266, 24, focused ? LIME : WHITE, game->title);
}

void library_grid_render(SDL_Renderer *r, const Library *l, int focus, const char *query, int key)
{
    background(r);
    label(r, 104, 58, 985, 52, WHITE, "Installed games");
    char count[256];
    snprintf(count, sizeof(count), "%d %s   /   %s", l->total,
             l->filter[0] ? (l->total == 1 ? "match" : "matches") : (l->total == 1 ? "game" : "games"),
             l->console[0] ? l->console : "PS5");
    label(r, 104, 127, 1050, 27, MUTED, count);
    char search[96];
    snprintf(search, sizeof(search), "Search%s%s", l->filter[0] ? "   /   " : "", l->filter);
    button(r, 1226, 79, 590, 76, search, focus == SEARCH);
    for (int i = 0; i < l->count; i++)
        draw_tile(r, &l->games[i], i, i == focus);
    if (!l->count) {
        const char *empty = l->working ? "Looking up game titles…" :
                            l->filter[0] ? "No matching games" : "No installed games found";
        label(r, 200, 435, -1520, 46, WHITE, empty);
        if (!l->working && l->filter[0])
            label(r, 200, 516, -1520, 30, MUTED, "Choose Search to edit or clear the filter.");
    }
    box(r, 104, 881, 1712, 2, 0, MUTED, 66);
    if (focus >= 0 && focus < l->count)
        label(r, 104, 903, 1340, 34, WHITE, l->games[focus].title);
    int pages = (l->total + GAME_LIMIT - 1) / GAME_LIMIT;
    if (pages > 1) {
        char page[72];
        snprintf(page, sizeof(page), "%s  Page %d of %d  %s", l->page ? "←" : "", l->page + 1,
                 pages, l->page + 1 < pages ? "→" : "");
        label(r, 1490, 905, -326, 28, LIME, page);
    }
    label(r, 104, 975, 1712, 26, MUTED, focus == SEARCH ?
          "OK   Search        ↓   Games        Back   Recently played" :
          "OK   Start game        ↑   Search above first row        ← →   Browse        Back   Recently played");
    if (query) keyboard(r, query, key);
}

static SDL_Keycode grid_key(const SDL_Event *event)
{
    if (event->type == SDL_KEYDOWN) {
        SDL_Keycode key = event->key.keysym.sym;
        if (event->key.repeat && key != SDLK_LEFT && key != SDLK_RIGHT &&
            key != SDLK_UP && key != SDLK_DOWN) return SDLK_UNKNOWN;
        if (key == 1073742094 || key == 403) return SDLK_ESCAPE;
        if (key == SDLK_KP_ENTER || key == SDLK_SPACE) return SDLK_RETURN;
        return key;
    }
    if (event->type == SDL_CONTROLLERBUTTONDOWN) {
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: return SDLK_UP;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return SDLK_DOWN;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return SDLK_LEFT;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return SDLK_RIGHT;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return SDLK_PAGEUP;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return SDLK_PAGEDOWN;
        case SDL_CONTROLLER_BUTTON_A: return SDLK_RETURN;
        case SDL_CONTROLLER_BUTTON_GUIDE:
        case SDL_CONTROLLER_BUTTON_B: return SDLK_ESCAPE;
        }
    }
    return SDLK_UNKNOWN;
}

static int move_key(int key, int dx, int dy)
{
    if (key >= SPACE) {
        if (dy < 0) return 27 + (key - SPACE) * 8 / 3;
        return SDL_clamp(key + dx, SPACE, APPLY);
    }
    int row = key / KEY_COLUMNS, column = key % KEY_COLUMNS;
    if (dy > 0 && row == 3) return SPACE + column * 4 / KEY_COLUMNS;
    return SDL_max(row + dy, 0) * KEY_COLUMNS + (column + dx + KEY_COLUMNS) % KEY_COLUMNS;
}

static int move_game(Library *l, int focus, SDL_Keycode key, int dx, int dy)
{
    if (focus == SEARCH) return dy > 0 && l->count ? 0 : SEARCH;
    if (dy < 0) return focus < COLUMNS ? SEARCH : focus - COLUMNS;
    if (dy > 0 && focus < COLUMNS && l->count > COLUMNS)
        return SDL_min(focus + COLUMNS, l->count - 1);
    int change = key == SDLK_PAGEUP ? -1 : key == SDLK_PAGEDOWN ? 1 : 0;
    if (dx) {
        int next = focus + dx;
        if (next >= 0 && next < l->count) return next;
        change = dx;
    }
    int page = l->page + change;
    if (change && page >= 0 && page * GAME_LIMIT < l->total &&
        library_browse(l, true, page, l->filter))
        return change > 0 ? 0 : l->count - 1;
    return focus;
}

int library_grid(SDL_Renderer *r, Library *l, AppConfig *cfg)
{
    if (!library_browse(l, true, 0, "")) return -1;
    int focus = l->count ? 0 : SEARCH, key = 0;
    bool editing = false;
    char query[sizeof(l->filter)] = {0};
    for (;;) {
        library_update(l, r, cfg);
        if (focus >= l->count) focus = l->count ? 0 : SEARCH;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            SDL_Keycode k = grid_key(&e);
            if (e.type == SDL_QUIT || k == SDLK_AC_HOME) return -2;
            if (!k) continue;
            if (k == SDLK_ESCAPE) {
                if (editing) {
                    editing = false;
                    continue;
                }
                library_browse(l, false, 0, "");
                return -1;
            }
            int dx = (k == SDLK_RIGHT) - (k == SDLK_LEFT);
            int dy = (k == SDLK_DOWN) - (k == SDLK_UP);
            if (editing) {
                size_t len = strlen(query);
                if (dx || dy)
                    key = move_key(key, dx, dy);
                else if (k == SDLK_RETURN && key == APPLY) {
                    if (library_browse(l, true, 0, query)) {
                        focus = l->count ? 0 : SEARCH;
                        editing = false;
                    }
                } else if (k == SDLK_RETURN && key == CLEAR)
                    query[0] = 0;
                else if (k == SDLK_BACKSPACE || (k == SDLK_RETURN && key == ERASE)) {
                    if (len) query[len - 1] = 0;
                } else if (len < 24) {
                    char ch = k == SDLK_RETURN ? (key == SPACE ? ' ' : alphabet[key]) :
                              k >= SDLK_0 && k <= SDLK_9 ? k :
                              k >= SDLK_a && k <= SDLK_z ? 'A' + k - SDLK_a : 0;
                    if (ch) {
                        query[len] = ch;
                        query[len + 1] = 0;
                    }
                }
            } else if (k == SDLK_RETURN) {
                if (focus != SEARCH) return focus;
                SDL_strlcpy(query, l->filter, sizeof(query));
                editing = true;
                key = 0;
            } else
                focus = move_game(l, focus, k, dx, dy);
        }
        library_grid_render(r, l, focus, editing ? query : NULL, key);
        SDL_RenderPresent(r);
        SDL_Delay(16);
    }
}
