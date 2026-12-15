#pragma once
#include "config.h"
#include <SDL2/SDL.h>
#define GAME_LIMIT 12
#define AVATAR_LIMIT 16
typedef struct {
    char title[256], id[96], url[1024], date[48], concept_id[25];
    SDL_Texture *cover;
} Game;
typedef struct {
    Game games[GAME_LIMIT];
    int count;
    bool persistent, signed_in, working, connect, unavailable, loading_covers;
    char message[192], console[128], state[48], code[512];
    SDL_Texture *qr, *banner, *portraits[AVATAR_LIMIT];
    bool with_logo;
    void *worker;
} Library;
void library_open(Library *l, const AppConfig *cfg, const char *path);
void library_close(Library *l);
void library_update(Library *l, SDL_Renderer *r, AppConfig *cfg);
void library_request(Library *l, int game);
