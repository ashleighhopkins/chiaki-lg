#pragma once
#include <SDL2/SDL.h>
#include "config.h"
#include "stats.h"

typedef enum { MENU_CLOSED, MENU_ROOT, MENU_PAD, MENU_GRAPH, MENU_END, MENU_PLAYERS } StreamPage;
typedef enum {
    MENU_NONE,
    MENU_RESUME,
    MENU_HOME,
    MENU_CENTRE,
    MENU_MIC,
    MENU_STATS,
    MENU_ADJUST,
    MENU_SAVE,
    MENU_DISCONNECT,
    MENU_SLEEP,
    MENU_SEATS
} StreamCommand;

typedef struct {
    StreamPage page;
    int row;
    int mic; // -1 unavailable, 0 muted, 1 on
    bool dirty, players_enabled, ps5;
    char notice[96];
} StreamMenu;

void stream_menu_open(StreamMenu *m, bool ps5, bool players);
StreamCommand stream_menu_key(StreamMenu *m, AppConfig *cfg, SDL_Keycode key, bool repeat);
void stream_menu_render(SDL_Renderer *r, const StreamMenu *m, const AppConfig *cfg,
                        const StatsOverlay *stats);
SDL_Keycode stream_menu_pointer(StreamMenu *m, int x, int y, bool click);
