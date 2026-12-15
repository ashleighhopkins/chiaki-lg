#pragma once

#include <SDL2/SDL.h>
#include <chiaki/log.h>
#include "config.h"

typedef enum {
    UI_RESULT_CONNECT,      // user chose to connect
    UI_RESULT_QUIT,         // user dismissed the setup/launcher screen
    UI_RESULT_ERROR,
} UIResult;

// Minimal fullscreen loading screen (SDL renderer).
// Call once per tick while you're doing blocking startup work.
// This draws, but does NOT call SDL_RenderPresent().
void ui_render_loading(SDL_Renderer *renderer, const char *base_text);

// As ui_render_loading, with a detail line in place of "Please wait".
void ui_render_status(SDL_Renderer *renderer, const char *base_text, const char *detail);

// Show the launcher/setup screen.
// Displayed on every launch. Lets the user:
//  - enter PS5 IP address
//  - import chiaki-ng config (chiaki-ng-Default.ini) into config.json
//  - connect to start the stream
// notice, if not NULL, is shown as the first status message (e.g. why a stream ended).
UIResult ui_run_registration(SDL_Renderer *renderer, AppConfig *cfg,
                             const char *config_path, ChiakiLog *log, const char *notice);

// Ask for the console's 4-digit login passcode (remote digits, or arrows + OK on
// the keypad; Back cancels). Returns UI_RESULT_CONNECT with pin filled in,
// UI_RESULT_QUIT on cancel, or UI_RESULT_ERROR once should_abort() returns true.
UIResult ui_run_pin_prompt(SDL_Renderer *renderer, bool incorrect, char pin[4],
                           bool (*should_abort)(void));

// Draw a semi-transparent stats overlay on top of the current frame.
// This draws, but does NOT call SDL_RenderPresent().
void ui_render_stats_overlay(SDL_Renderer *renderer, const char *text);

// Draw temporary pop up at launch for stats overlay
void ui_render_hint(SDL_Renderer *r, const char *text, float opacity);