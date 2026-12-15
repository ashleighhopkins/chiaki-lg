#pragma once
#include <stdbool.h>
#include <SDL2/SDL.h>

#define LIME 0xcddc28
#define INK 0x101923
#define WHITE 0xf7fafc
#define MUTED 0xb7c8d6
#define PANEL 0x233443
#define TILE 0x334859
void background(SDL_Renderer *r);
void box(SDL_Renderer *r, int x, int y, int w, int h, int rad, int color, int alpha);
void label(SDL_Renderer *r, int x, int y, int width, int size, int color, const char *text);
void button(SDL_Renderer *r, int x, int y, int w, int h, const char *title, bool focus);
void paint_free(void);
void fade_label(SDL_Renderer *r, int x, int y, int width, int size, int c, const char *text,
                float alpha);
void fit_texture(SDL_Renderer *r, SDL_Texture *texture, int x, int y, int width, int height);
void draw_console(SDL_Renderer *r, bool ps5);
