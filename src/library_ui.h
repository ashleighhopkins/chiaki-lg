#pragma once
#include "library.h"

// -2 window closed, -1 return to recents, otherwise the selected page slot.
int library_grid(SDL_Renderer *r, Library *l, AppConfig *cfg);

// focus = -1 for Search. A non-null query displays the on-screen keyboard.
void library_grid_render(SDL_Renderer *r, const Library *l, int focus, const char *query, int key);
