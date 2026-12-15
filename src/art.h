#pragma once
#include <stdbool.h>
#include <SDL2/SDL.h>
typedef enum { COVER, AVATAR, BACKDROP, FIGURE, LOGO, HARDWARE } ArtworkKind;
SDL_Surface *art_decode(const unsigned char *data, int len, ArtworkKind kind);
SDL_Surface *art_banner(SDL_Surface *background, SDL_Surface *figure, SDL_Surface *logo);
SDL_Texture *art_texture(SDL_Renderer *r, SDL_Surface *s);
SDL_Texture *art_console(SDL_Renderer *r, bool ps5);
