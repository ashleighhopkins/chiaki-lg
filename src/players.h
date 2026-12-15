#pragma once
#include "config.h"
#include "couch.h"
#include "input.h"

typedef struct {
    Couch *couch;
    InputContext *input;
    const AppConfig *cfg;
    int profile[4];
    bool attached[4], available[4], lost[4];
    int row, pin_pad, focus, entered;
    bool resume;
    char digits[5];
} Players;

void players_init(Players *p, Couch *couch, InputContext *input, const AppConfig *cfg);
void players_tick(Players *p); // advances couch even when the panel is closed
bool players_key(Players *p, SDL_Keycode key, bool repeat);
void players_render(SDL_Renderer *renderer, const Players *p);
void players_close(Players *p);
void players_fini(Players *p);
bool players_resume(Players *p);
SDL_Keycode players_pointer(Players *p, int x, int y, bool click);
const char *players_status_text(const Players *p, unsigned pad);
