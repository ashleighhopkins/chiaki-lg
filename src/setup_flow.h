#pragma once
#include "ui.h"

typedef enum { SETUP_BACK, SETUP_SAVED, SETUP_IMPORT, SETUP_QUIT, SETUP_FAILED } SetupAction;
SetupAction setup_run(SDL_Renderer *r, const AppConfig *cfg, const char *path);
void setup_render(SDL_Renderer *r, const AppConfig *cfg, int row, int inactive);
