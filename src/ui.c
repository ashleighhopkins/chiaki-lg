#include "ui.h"
#include "quality.h"
#include <time.h>
#include "config.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <json-c/json.h>
#include <arpa/inet.h>
#include <ctype.h>

#include "config_import.h"
#include "app_log.h"
#include <chiaki/log.h>
#define WEBOS_KEY_BACK 1073742094
#define WEBOS_KEY_RED 403
typedef enum {
    SET_RESOLUTION = 0, /* VIDEO group */
    SET_FPS,
    SET_BITRATE,
    SET_CODEC,
    SET_PS5, /* SESSION group — must match render order below */
    SET_WAKE_ON_START,
    SET_SLEEP_ON_EXIT,
    SET_HW_DECODER, /* DEVELOPER group */
    SET_LOG_LEVEL,
    SET_RETURN,
    SET_COUNT
} SettingsFocus;

typedef struct {
    int w, h;
    const char *label;
} ResOption;

static const ResOption RES_OPTIONS[] = {
    {1280, 720, "720p"},
    {1920, 1080, "1080p"},
    {2560, 1440, "1440p"},
    {3840, 2160, "2160p"},
};
static const int FPS_OPTIONS[] = {30, 60};
static const int BITRATE_OPTIONS[] = {5000, 10000, 15000, 25000, 35000, 45000, 0};
enum { AUTO_BITRATE = SDL_arraysize(BITRATE_OPTIONS) - 1 };
static const char *CODEC_OPTIONS[] = {"h264", "h265", "h265_hdr"};
static const char *CODEC_LABELS[] = {"H.264 (AVC)", "H.265 (HEVC)", "HEVC · HDR Auto"};
static const char *LOG_LEVEL_STRS[] = {"off", "error", "warning", "info", "verbose", "debug"};
static const char *LOG_LEVEL_LABELS[] = {"Off", "Error", "Warning", "Info", "Verbose", "Debug"};

static const char *ui_log_level_to_string(int mask)
{
    if (mask == 0)
        return "off";
    if (mask & CHIAKI_LOG_DEBUG)
        return "debug";
    if (mask & CHIAKI_LOG_VERBOSE)
        return "verbose";
    if (mask & CHIAKI_LOG_INFO)
        return "info";
    if (mask & CHIAKI_LOG_WARNING)
        return "warning";
    return "error";
}

static int ui_log_level_from_string(const char *s)
{
    if (!s || !s[0] || !strcmp(s, "off"))
        return 0;
    if (!strcmp(s, "error"))
        return CHIAKI_LOG_ERROR;
    if (!strcmp(s, "warning"))
        return CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING;
    if (!strcmp(s, "info"))
        return CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING | CHIAKI_LOG_INFO;
    if (!strcmp(s, "verbose"))
        return CHIAKI_LOG_ALL & ~CHIAKI_LOG_DEBUG;
    if (!strcmp(s, "debug"))
        return CHIAKI_LOG_ALL;
    return CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING;
}

static int ui_find_resolution_idx(const AppConfig *cfg)
{
    int w = cfg ? cfg->video_width : 1920, h = cfg ? cfg->video_height : 1080;
    for (int i = 0; i < (int)(sizeof(RES_OPTIONS) / sizeof(RES_OPTIONS[0])); i++)
        if (RES_OPTIONS[i].w == w && RES_OPTIONS[i].h == h)
            return i;
    return 1;
}
static int ui_find_fps_idx(const AppConfig *cfg)
{
    int fps = cfg ? cfg->video_fps : 60;
    for (int i = 0; i < (int)(sizeof(FPS_OPTIONS) / sizeof(FPS_OPTIONS[0])); i++)
        if (FPS_OPTIONS[i] == fps)
            return i;
    return 1;
}
static int ui_manual_bitrate_idx(const AppConfig *cfg)
{
    int br = cfg ? cfg->video_bitrate : 15000;
    for (int i = 0; i < AUTO_BITRATE; i++)
        if (BITRATE_OPTIONS[i] == br)
            return i;
    int best = 2, best_diff = 1000000;
    for (int i = 0; i < AUTO_BITRATE; i++) {
        int d = BITRATE_OPTIONS[i] - br;
        if (d < 0)
            d = -d;
        if (d < best_diff) {
            best_diff = d;
            best = i;
        }
    }
    return best;
}
static int ui_find_bitrate_idx(const AppConfig *cfg)
{
    return cfg && cfg->auto_bitrate ? AUTO_BITRATE : ui_manual_bitrate_idx(cfg);
}
static int ui_find_codec_idx(const AppConfig *cfg)
{
    const char *c = (cfg && cfg->video_codec) ? cfg->video_codec : "h265";
    for (int i = 0; i < 3; i++)
        if (!strcmp(CODEC_OPTIONS[i], c))
            return i;
    return 1;
}
static int ui_find_log_level_idx(const AppConfig *cfg)
{
    const char *s =
        ui_log_level_to_string(cfg ? cfg->log_level : (CHIAKI_LOG_ERROR | CHIAKI_LOG_WARNING));
    for (int i = 0; i < 6; i++)
        if (!strcmp(LOG_LEVEL_STRS[i], s))
            return i;
    return 2;
}

#include "paint.h"
#include "library.h"
#include "library_ui.h"
#include "setup_flow.h"
#define PIN_DIGITS 4
static SDL_Keycode menu_key(SDL_Event e)
{
    if (e.type == SDL_KEYDOWN)
        return e.key.keysym.sym;
    if (e.type != SDL_CONTROLLERBUTTONDOWN)
        return SDLK_UNKNOWN;
    switch (e.cbutton.button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
        return SDLK_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        return SDLK_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
        return SDLK_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
        return SDLK_RIGHT;
    case SDL_CONTROLLER_BUTTON_A:
        return SDLK_RETURN;
    case SDL_CONTROLLER_BUTTON_B:
    case SDL_CONTROLLER_BUTTON_GUIDE:
        return SDLK_ESCAPE;
    default:
        return SDLK_UNKNOWN;
    }
}
static bool back(SDL_Keycode k)
{
    return k == WEBOS_KEY_BACK || k == WEBOS_KEY_RED || k == SDLK_ESCAPE;
}
static bool ok(SDL_Keycode k)
{
    return k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE;
}

static void ui_render_settings_screen(SDL_Renderer *r, const AppConfig *cfg, int focus, const char *msg,
                                      int res, int fps, int br, int codec, int log)
{
    background(r);
    label(r, 360, 62, 800, 52, WHITE, "Settings");
    label(r, 1370, 77, 200, 28, LIME, msg);
    const char *names[] = {"Resolution", "Frame rate",    "Bitrate",       "Video codec",
                           "Console",    "Wake on start", "Sleep on exit", "Hardware decoding",
                           "Log level",  "Return"};
    char rate[32], bitrate[32];
    snprintf(rate, sizeof(rate), "%d fps", FPS_OPTIONS[fps]);
    if (br == AUTO_BITRATE) {
        int next =
            quality_start(RES_OPTIONS[res].h, cfg->auto_next_kbps, cfg->auto_sample_time, time(NULL));
        snprintf(bitrate, sizeof(bitrate), "Auto · %d Mbps", next / 1000);
    } else {
        snprintf(bitrate, sizeof(bitrate), "%d Mbps", BITRATE_OPTIONS[br] / 1000);
    }
    const char *values[] = {RES_OPTIONS[res].label,
                            rate,
                            bitrate,
                            CODEC_LABELS[codec],
                            cfg->ps5 ? "PS5" : "PS4",
                            cfg->wakeup ? "On" : "Off",
                            cfg->sleep_on_exit ? "On" : "Off",
                            cfg->hw_decode ? "On" : "Off",
                            LOG_LEVEL_LABELS[log],
                            ""};
    for (int i = 0; i < SET_COUNT; i++) {
        int y = 162 + i * 80;
        if (i == focus)
            box(r, 355, y - 5, 1210, 74, 21, LIME, 255);
        box(r, 360, y, 1200, 64, 16, i == focus ? INK : PANEL, 255);
        label(r, 392, y + 12, 650, 30, i == focus ? LIME : WHITE, names[i]);
        label(r, 1130, y + 12, -380, 30, WHITE, values[i]);
        if (i == focus && i != SET_RETURN) {
            label(r, 1100, y + 6, 50, 38, LIME, "‹");
            label(r, 1500, y + 6, 50, 38, LIME, "›");
        }
    }
    const char *help = "↑ ↓   Choose a setting        ← →   Change        Back   Return";
    if (focus == SET_BITRATE)
        help = br == AUTO_BITRATE ? "Live feedback • Target updates on reconnect • OK returns to manual"
                                  : "OK   Use Auto        ← →   Choose a bitrate        Back   Return";
    if (focus == SET_CODEC)
        help = !cfg->ps5    ? "PS4 streams use H.264."
               : codec == 2 ? "HDR Auto follows the PS5 signal. Unsupported video falls back to SDR."
                            : "Choose HEVC · HDR Auto to use HDR with supported games.";
    if (focus == SET_RESOLUTION)
        help = "Requested size only. Press Up during play to see the received resolution.";
    label(r, 360, 973, 1350, 28, MUTED, help);
}

static void keypad(SDL_Renderer *r, bool pin, int focus)
{
    const char *keys[] = {"1", "2",
                          "3", "4",
                          "5", "6",
                          "7", "8",
                          "9", pin ? "Delete" : ".",
                          "0", pin ? "Cancel" : "Delete"};
    for (int i = 0; i < 12; i++)
        button(r, 648 + i % 3 * 214, 366 + i / 3 * 118, 196, 98, keys[i], i == focus);
    if (!pin)
        button(r, 648, 838, 624, 80, "Done", focus == 12);
}
static void render_pin_prompt(SDL_Renderer *r, bool incorrect, int entered, int focus)
{
    background(r);
    label(r, 0, 100, -1920, 50, WHITE, "Enter your PS5 login passcode");
    label(r, 0, 184, -1920, 30, incorrect ? 0xffb9a6 : MUTED,
          incorrect ? "Incorrect passcode. Try again." : "Use the number keys or select a digit.");
    for (int i = 0; i < 4; i++) {
        box(r, 758 + i * 106, 257, 86, 70, 16, PANEL, 255);
        if (i < entered)
            box(r, 789 + i * 106, 280, 24, 24, 12, LIME, 255);
    }
    keypad(r, true, focus);
    label(r, 0, 907, -1920, 28, MUTED, "Back   Cancel");
}
void ui_render_status(SDL_Renderer *r, const char *title, const char *detail)
{
    background(r);
    int n = SDL_GetTicks() / 180 % 3;
    for (int i = 0; i < 3; i++)
        box(r, 909 + i * 40, 394, 22, 22, 11, i == n ? LIME : TILE, 255);
    label(r, 120, 464, -1680, 52, WHITE, title);
    label(r, 120, 568, -1680, 32, MUTED, detail);
}
void ui_render_loading(SDL_Renderer *r, const char *title)
{
    ui_render_status(r, title, "Please wait");
}
void ui_render_stats_overlay(SDL_Renderer *r, const char *text)
{
    if (!text || !*text)
        return;
    char buf[4096];
    SDL_strlcpy(buf, text, sizeof(buf));
    int count = 1, longest = 0, length = 0;
    for (char *p = buf; *p; p++) {
        if (*p == '\n') {
            count++;
            length = 0;
        } else {
            length++;
            longest = SDL_max(length, longest);
        }
    }
    int w = SDL_clamp(longest * 16 + 56, 480, 1800);
    box(r, 48, 48, w, 96 + count * 35, 22, INK, 231);
    label(r, 76, 65, w - 56, 28, LIME, "Stream statistics");
    char *save = NULL;
    int y = 116;
    for (char *v = strtok_r(buf, "\n", &save); v && y < 1020; v = strtok_r(NULL, "\n", &save), y += 35)
        label(r, 76, y, w - 56, 26, WHITE, v);
}
void ui_render_hint(SDL_Renderer *r, const char *text, float opacity)
{
    if (opacity <= 0)
        return;
    box(r, 550, 904, 820, 80, 24, INK, 226 * opacity);
    fade_label(r, 570, 925, -780, 28, LIME, text, opacity);
}
UIResult ui_run_pin_prompt(SDL_Renderer *renderer, bool incorrect, char pin[4],
                           bool (*should_abort)(void))
{
    int entered = 0;
    int focus = 0; /* keypad index 0..11 */
    UIResult result = UI_RESULT_ERROR;

    {
        SDL_Event _d;
        while (SDL_PollEvent(&_d)) {
        }
    } /* drop keys pressed before the prompt */

    while (!should_abort()) {
        SDL_Event ev;
        int digit = -1;
        bool del = false, cancel = false;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                cancel = true;
                break;
            }

            SDL_Keycode sym = menu_key(ev);
            if (ev.type == SDL_KEYDOWN && ev.key.repeat && sym != SDLK_LEFT && sym != SDLK_RIGHT &&
                sym != SDLK_UP && sym != SDLK_DOWN)
                continue;
            if (back(sym)) {
                cancel = true;
                break;
            }
            if (sym >= SDLK_0 && sym <= SDLK_9)
                digit = (int)(sym - SDLK_0);
            else if (sym >= SDLK_KP_1 && sym <= SDLK_KP_9)
                digit = (int)(sym - SDLK_KP_1) + 1;
            else if (sym == SDLK_KP_0)
                digit = 0;
            else if (sym == SDLK_BACKSPACE)
                del = true;
            else if (sym == SDLK_UP && focus >= 3)
                focus -= 3;
            else if (sym == SDLK_DOWN && focus < 9)
                focus += 3;
            else if (sym == SDLK_LEFT && focus % 3 > 0)
                focus--;
            else if (sym == SDLK_RIGHT && focus % 3 < 2)
                focus++;
            else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
                if (focus < 9)
                    digit = focus + 1;
                else if (focus == 9)
                    del = true;
                else if (focus == 10)
                    digit = 0;
                else
                    cancel = true;
            }
            if (digit >= 0 || del)
                break;
        }
        if (cancel) {
            result = UI_RESULT_QUIT;
            break;
        }
        if (del && entered > 0)
            entered--;
        if (digit >= 0 && entered < PIN_DIGITS)
            pin[entered++] = (char)('0' + digit);
        if (entered == PIN_DIGITS) {
            result = UI_RESULT_CONNECT;
            break;
        }

        render_pin_prompt(renderer, incorrect, entered, focus);
        SDL_RenderPresent(renderer);
        SDL_Delay(16);
    }
    if (result != UI_RESULT_CONNECT)
        memset(pin, 0, PIN_DIGITS);
    return result;
}
static bool ui_has_keys(const AppConfig *cfg)
{
    return cfg && cfg->psn_account_id_b64 && cfg->psn_account_id_b64[0] && cfg->registered_key_b64 &&
           cfg->registered_key_b64[0] && cfg->rp_key_b64 && cfg->rp_key_b64[0] &&
           strlen(cfg->registered_key_b64) >= 8;
}

static bool ui_valid_ipv4(const char *s)
{
    if (!s || !s[0])
        return false;
    struct in_addr a;
    return inet_pton(AF_INET, s, &a) == 1;
}

static bool save_console(const char *config_path, const char *host, AppConfig *cfg)
{
    if (!config_path || !host || !host[0])
        return false;
    struct json_object *root = json_object_from_file(config_path);
    if (!root)
        return false;
    if (cfg) {
        json_object_object_add(root, "last_profile", json_object_new_int(cfg->profile));
        json_object_object_add(root, "last_account", json_object_new_string(cfg->psn_account_id_b64));
    }
    json_object_object_add(root, "host", json_object_new_string(host));
    int rc = config_save(config_path, root);
    json_object_put(root);
    return rc == 0;
}

static bool ui_write_settings_json(const char *config_path, const AppConfig *cfg)
{
    if (!config_path || !cfg)
        return false;
    struct json_object *root = json_object_from_file(config_path);
    if (!root)
        return false;

#define SET_INT(k, v)                                                                                  \
    json_object_object_del(root, k);                                                                   \
    json_object_object_add(root, k, json_object_new_int(v))
#define SET_BOOL(k, v)                                                                                 \
    json_object_object_del(root, k);                                                                   \
    json_object_object_add(root, k, json_object_new_boolean(v))
#define SET_STR(k, v)                                                                                  \
    json_object_object_del(root, k);                                                                   \
    json_object_object_add(root, k, json_object_new_string(v))

    SET_INT("video_width", cfg->video_width);
    SET_INT("video_height", cfg->video_height);
    SET_INT("video_fps", cfg->video_fps);
    SET_INT("video_bitrate", cfg->video_bitrate);
    SET_BOOL("auto_bitrate", cfg->auto_bitrate);
    if (!cfg->auto_bitrate || !cfg->auto_sample_time) {
        json_object_object_del(root, "auto_next_kbps");
        json_object_object_del(root, "auto_sample_time");
    }
    SET_BOOL("ps5", cfg->ps5);
    SET_BOOL("hw_decode", cfg->hw_decode);
    SET_BOOL("wakeup", cfg->wakeup);
    SET_BOOL("sleep_on_exit", cfg->sleep_on_exit);
    SET_STR("video_codec", (cfg->video_codec && cfg->video_codec[0]) ? cfg->video_codec : "h265");
    SET_STR("log_level", ui_log_level_to_string(cfg->log_level));

#undef SET_INT
#undef SET_BOOL
#undef SET_STR

    int rc = config_save(config_path, root);
    json_object_put(root);
    return rc == 0;
}

static void ui_reload_cfg(AppConfig *cfg, const char *config_path)
{
    if (!cfg)
        return;
    int profile = cfg->profile;
    AppConfig fresh;
    if (config_load(&fresh, config_path))
        return;
    config_free(cfg);
    *cfg = fresh;
    config_use_profile(cfg, profile);
}

static void ui_build_ini_path(const char *config_path, char *out, size_t outlen)
{
    if (!out || outlen == 0)
        return;
    out[0] = '\0';
    if (!config_path) {
        snprintf(out, outlen, "chiaki-ng-Default.ini");
        return;
    }
    const char *slash = strrchr(config_path, '/');
    if (!slash) {
        snprintf(out, outlen, "chiaki-ng-Default.ini");
        return;
    }
    size_t dirlen = (size_t)(slash - config_path);
    if (dirlen + 1 >= outlen)
        dirlen = outlen - 2;
    memcpy(out, config_path, dirlen);
    out[dirlen] = '\0';
    snprintf(out + dirlen, outlen - dirlen, "/chiaki-ng-Default.ini");
}

static void ui_set_codec(AppConfig *cfg, const char *codec)
{
    if (!cfg)
        return;
    if (!codec)
        codec = "h265";
    if (cfg->video_codec && !strcmp(cfg->video_codec, codec))
        return;
    free(cfg->video_codec);
    cfg->video_codec = strdup(codec);
}

static void ui_apply_settings_indices(AppConfig *cfg, int res_idx, int fps_idx, int br_idx,
                                      int codec_idx, int log_idx)
{
    if (!cfg)
        return;
    if (res_idx < 0 || res_idx >= (int)(sizeof(RES_OPTIONS) / sizeof(RES_OPTIONS[0])))
        res_idx = 1;
    if (fps_idx < 0 || fps_idx >= (int)(sizeof(FPS_OPTIONS) / sizeof(FPS_OPTIONS[0])))
        fps_idx = 1;
    if (br_idx < 0 || br_idx >= (int)(sizeof(BITRATE_OPTIONS) / sizeof(BITRATE_OPTIONS[0])))
        br_idx = 2;
    if (codec_idx < 0 || codec_idx >= 3)
        codec_idx = 1;
    if (log_idx < 0 || log_idx >= 6)
        log_idx = 2;

    if (cfg->video_height != RES_OPTIONS[res_idx].h || cfg->auto_bitrate != (br_idx == AUTO_BITRATE)) {
        cfg->auto_next_kbps = 0;
        cfg->auto_sample_time = 0;
    }
    cfg->auto_bitrate = br_idx == AUTO_BITRATE;
    cfg->video_width = RES_OPTIONS[res_idx].w;
    cfg->video_height = RES_OPTIONS[res_idx].h;
    cfg->video_fps = FPS_OPTIONS[fps_idx];
    if (!cfg->auto_bitrate)
        cfg->video_bitrate = BITRATE_OPTIONS[br_idx];
    ui_set_codec(cfg, CODEC_OPTIONS[codec_idx]);
    cfg->log_level = ui_log_level_from_string(LOG_LEVEL_STRS[log_idx]);
}

/* ══════════════════════════════════════════════════════════════════════════
 * Settings event loop
 * ══════════════════════════════════════════════════════════════════════════ */

static void ui_run_settings(SDL_Renderer *renderer, AppConfig *cfg, const char *config_path)
{
    if (!renderer || !cfg)
        return;

    int res_idx = ui_find_resolution_idx(cfg);
    int fps_idx = ui_find_fps_idx(cfg);
    int br_idx = ui_find_bitrate_idx(cfg);
    int codec_idx = ui_find_codec_idx(cfg);
    int log_idx = ui_find_log_level_idx(cfg);
    int focus = SET_RESOLUTION;
    char msg[256] = {0};

    bool wants_exit = false;

    while (1) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                wants_exit = true;
                continue;
            }
            if (ev.type == SDL_KEYDOWN) {
                SDL_Keycode sym = ev.key.keysym.sym;
                if (sym == SDLK_ESCAPE || sym == WEBOS_KEY_BACK || sym == WEBOS_KEY_RED) {
                    wants_exit = true;
                    continue;
                }

                if (sym == SDLK_UP && focus > 0)
                    focus--;
                else if (sym == SDLK_DOWN && focus < SET_RETURN)
                    focus++;
                else {
                    bool fwd = (sym == SDLK_RIGHT || sym == SDLK_RETURN || sym == SDLK_KP_ENTER ||
                                sym == SDLK_SPACE);
                    if (!fwd && sym != SDLK_LEFT)
                        continue;
                    bool changed = false;
                    int n;

                    if (focus == SET_RESOLUTION) {
                        n = (int)(sizeof(RES_OPTIONS) / sizeof(RES_OPTIONS[0]));
                        res_idx = (res_idx + (fwd ? 1 : -1) + n) % n;
                        changed = true;
                    } else if (focus == SET_FPS) {
                        n = (int)(sizeof(FPS_OPTIONS) / sizeof(FPS_OPTIONS[0]));
                        fps_idx = (fps_idx + (fwd ? 1 : -1) + n) % n;
                        changed = true;
                    } else if (focus == SET_BITRATE) {
                        if (ok(sym)) {
                            if (ev.key.repeat)
                                continue;
                            br_idx = cfg->auto_bitrate ? ui_manual_bitrate_idx(cfg) : AUTO_BITRATE;
                        } else {
                            n = (int)SDL_arraysize(BITRATE_OPTIONS);
                            br_idx = (br_idx + (fwd ? 1 : -1) + n) % n;
                        }
                        changed = true;
                    } else if (focus == SET_CODEC) {
                        codec_idx = (codec_idx + (fwd ? 1 : -1) + 3) % 3;
                        changed = true;
                    } else if (focus == SET_LOG_LEVEL) {
                        log_idx = (log_idx + (fwd ? 1 : -1) + 6) % 6;
                        changed = true;
                    } else if (focus == SET_PS5) {
                        cfg->ps5 = !cfg->ps5;
                        changed = true;
                    } else if (focus == SET_HW_DECODER) {
                        cfg->hw_decode = !cfg->hw_decode;
                        changed = true;
                    } else if (focus == SET_WAKE_ON_START) {
                        cfg->wakeup = !cfg->wakeup;
                        changed = true;
                    } else if (focus == SET_SLEEP_ON_EXIT) {
                        cfg->sleep_on_exit = !cfg->sleep_on_exit;
                        changed = true;
                    } else if (focus == SET_RETURN) {
                        wants_exit = true;
                        continue;
                    }

                    if (changed) {
                        ui_apply_settings_indices(cfg, res_idx, fps_idx, br_idx, codec_idx, log_idx);
                        if (!ui_write_settings_json(config_path, cfg))
                            snprintf(msg, sizeof(msg), "Failed to write config.json");
                        else
                            snprintf(msg, sizeof(msg), "Saved.");
                    }
                }
            } else if (ev.type == SDL_CONTROLLERBUTTONDOWN) {
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_B ||
                    ev.cbutton.button == SDL_CONTROLLER_BUTTON_GUIDE) {
                    wants_exit = true;
                    continue;
                }

                SDL_Keycode fake_sym = 0;
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_UP)
                    fake_sym = SDLK_UP;
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_DOWN)
                    fake_sym = SDLK_DOWN;
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_LEFT)
                    fake_sym = SDLK_LEFT;
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
                    fake_sym = SDLK_RIGHT;
                else if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_A)
                    fake_sym = SDLK_RETURN;

                if (fake_sym) {
                    SDL_Event fake;
                    memset(&fake, 0, sizeof(fake));
                    fake.type = SDL_KEYDOWN;
                    fake.key.keysym.sym = fake_sym;
                    SDL_PushEvent(&fake);
                }
            }
        }

        /* If Back/B/Return was pressed, finish draining the current event
         * batch, wait for any companion events, drain again, then return
         * cleanly to the launcher. */
        if (wants_exit) {
            SDL_Delay(150);
            SDL_PumpEvents();
            {
                SDL_Event _d;
                while (SDL_PollEvent(&_d)) {
                }
            }
            return;
        }

        ui_render_settings_screen(renderer, cfg, focus, msg, res_idx, fps_idx, br_idx, codec_idx,
                                  log_idx);
        SDL_RenderPresent(renderer);
        SDL_Delay(16);
    }
}

enum {
    PLAY,
    SETTINGS,
    SETUP,
    INTERNET,
    ACCOUNT,
    PROFILE,
    GAMES,
    ADDRESS,
    IMPORT,
    EDIT,
    LOGIN,
    START,
    LIBRARY
};
typedef struct {
    int focus, person, game, key;
    char address[64], notice[256];
} Home;

static const char *person(const AppConfig *cfg, int i, char fallback[48])
{
    if (i >= cfg->profile_count)
        return "Local player";
    const char *name = cfg->profiles[i].name;
    snprintf(fallback, 48, "Player %d", i + 1);
    return name && name[0] ? name : fallback;
}

static void home_screen(SDL_Renderer *r, const AppConfig *cfg, const Home *h, const Library *l)
{
    background(r);
    int f = h->focus;
    char name[48];
    if (f == EDIT) {
        label(r, 0, 103, -1920, 50, WHITE, "Console address");
        label(r, 0, 227, -1920, 44, LIME, h->address[0] ? h->address : "Enter the local IP address");
        keypad(r, false, h->key);
        return;
    }
    if (f == ADDRESS || f == IMPORT) {
        label(r, 300, 140, 1300, 52, WHITE, "Set up your console");
        label(r, 300, 262, 1300, 32, MUTED, "1    Enter the console’s local IP address.");
        button(r, 300, 332, 1320, 92, h->address[0] ? h->address : "Enter address", f == ADDRESS);
        label(r, 300, 492, 1400, 32, MUTED,
              "2    Copy chiaki-ng-Default.ini to the app folder on the TV.");
        button(r, 300, 568, 1320, 92, "Import registration", f == IMPORT);
        label(r, 300, 744, 1320, 28, LIME, h->notice);
        label(r, 300, 897, 1320, 28, MUTED, "Back   Return to consoles");
        return;
    }
    if (f == LOGIN || f == START) {
        label(r, 152, 288, 980, 52, WHITE, f == LOGIN ? "Sign in with your phone" : "Start game");
        label(r, 152, 383, 920, 34, LIME,
              f == LOGIN ? person(cfg, cfg->profile, name) : l->games[h->game].title);
        label(r, 152, 475, 940, 30, WHITE, l->message);
        if (f == LOGIN && l->working)
            label(r, 152, 552, 940, 28, MUTED, "Use the same account as this console profile.");
        if (f == LOGIN && l->qr)
            SDL_RenderCopy(r, l->qr, NULL, &(SDL_Rect){1160, 244, 592, 592});
        button(r, 152, 683, 330, 80, l->working ? "Cancel" : "Return", true);
        return;
    }
    label(r, 104, 50, 540, 52, WHITE, "Consoles");
    int pitch = cfg->profile_count <= 2 ? 456 : cfg->profile_count == 3 ? 396 : 300;
    int first = SDL_max(0, (f == PROFILE ? h->person : cfg->profile) - 3);
    for (int i = first; i < cfg->profile_count && i < first + 4; i++) {
        int x = 1832 - pitch * SDL_min(4, cfg->profile_count) + pitch * (i - first);
        bool selected = i == cfg->profile, focus = f == PROFILE && i == h->person;
        if (focus)
            box(r, x - 5, 43, pitch - 8, 90, 30, LIME, 255);
        box(r, x, 48, pitch - 18, 80, 25, focus ? INK : PANEL, 255);
        int tint = selected ? LIME : 0x7cb7ed;
        box(r, x + 12, 58, 60, 60, 30, tint, 255);
        if (i < AVATAR_LIMIT && l->portraits[i])
            fit_texture(r, l->portraits[i], x + 14, 60, 56, 56);
        else {
            box(r, x + 32, 69, 20, 20, 10, INK, 255);
            box(r, x + 23, 92, 38, 16, 8, INK, 255);
        }
        label(r, x + 84, 69, pitch - 116, 28, selected ? LIME : WHITE, person(cfg, i, name));
        if (selected)
            box(r, x + 90, 115, 44, 4, 2, LIME, 255);
    }
    box(r, 104, 174, 1712, 378, 32, PANEL, 255);
    if (l->banner && l->count) {
        SDL_RenderCopy(r, l->banner, NULL, &(SDL_Rect){104, 174, 1712, 378});
        if (!l->with_logo) {
            box(r, 1348, 304, 432, 82, 20, INK, 190);
            label(r, 1362, 325, -404, 32, WHITE, l->games[0].title);
        }
        box(r, 1445, 442, 300, 61, 30, INK, 186);
        label(r, 1445, 455, -300, 26, WHITE, "Continue");
    } else if (l->count) {
        fit_texture(r, l->games[0].cover, 1456, 210, 302, 302);
        label(r, 1024, 300, 406, 26, LIME, "Continue");
        label(r, 1024, 348, 414, 32, WHITE, l->games[0].title);
    }
    draw_console(r, cfg->ps5);
    label(r, 342, 228, 610, 26, WHITE,
          cfg->ps5 ? "P L A Y S T A T I O N   5" : "P L A Y S T A T I O N   4");
    label(r, 340, 272, 643, 52, WHITE, l->console[0] ? l->console : (cfg->ps5 ? "PS5" : "PS4"));
    label(r, 342, 353, 620, 30, WHITE, person(cfg, cfg->profile, name));
    box(r, 1496, 195, 283, 58, 29, INK, 202);
    box(r, 1520, 216, 16, 16, 8, !strcmp(l->state, "Ready") ? LIME : 0xf0b675, 255);
    label(r, 1544, 207, -219, 26, WHITE, l->state[0] ? l->state : "Setup needed");
    button(r, 342, 433, 190, 74, "▶   Play", f == PLAY);
    button(r, 556, 433, 191, 74, "Settings", f == SETTINGS);
    button(r, 771, 433, 171, 74, "Setup", f == SETUP);
    if (cfg->ps5)
        button(r, 966, 433, 187, 74, "Internet", f == INTERNET);
    if (l->installed_count) {
        char title[48];
        snprintf(title, sizeof(title), "All games  ·  %d", l->installed_count);
        button(r, l->count ? 995 : 936, l->count ? 568 : 800, 388, l->count ? 56 : 82, title,
               f == LIBRARY);
    }
    if (l->count) {
        label(r, 104, 570, 1100, 34, WHITE, "Recently played");
        button(r, 1420, 568, 396, 56, l->persistent ? "Refresh games" : "Stay signed in", f == ACCOUNT);
        int start = SDL_max(h->game - 4, 0);
        for (int i = start; i < l->count && i < start + 5; i++) {
            int x = 104 + 356 * (i - start);
            bool focus = f == GAMES && i == h->game;
            if (focus)
                box(r, x - 7, 635, 302, 302, 25, LIME, 255);
            box(r, x, 642, 288, 288, 18, INK, 255);
            if (l->games[i].cover)
                fit_texture(r, l->games[i].cover, x, 642, 288, 288);
            else
                label(r, x + 8, 766, -272, 28, MUTED, l->games[i].title);
            label(r, x, 944, 294, 25, focus ? LIME : WHITE, l->games[i].title);
        }
    } else {
        label(r, 104, 632, 1550, 38, WHITE,
              l->signed_in ? "Recently played" : "Play on your home network");
        label(r, 104, 704, 1712, 30, MUTED,
              l->signed_in ? "Your games will appear here."
                           : "No sign-in is needed to play with a registered profile.");
        button(r, 104, 800, 786, 82,
               l->signed_in     ? (l->persistent ? "Refresh games" : "Stay signed in")
               : l->unavailable ? "About artwork and recent games"
                                : "Sign in for artwork and recent games",
               f == ACCOUNT);
    }
    const char *note = h->notice[0] ? h->notice : l->message;
    label(r, 104, 986, 1712, 28, *note ? LIME : MUTED,
          *note ? note
                : "↑ ↓   Move between rows        ← →   Choose        OK   Select        Back   Exit");
}

static void move_focus(Home *h, const AppConfig *cfg, const Library *l, int dx, int dy)
{
    int f = h->focus;
    if (f == EDIT) {
        int k = h->key;
        if (dy && k == 12) {
            if (dy < 0)
                k = 10;
        } else if (dy && k + dy * 3 >= 0)
            k = SDL_min(k + dy * 3, 12);
        else if (k < 12 && k % 3 + dx >= 0 && k % 3 + dx < 3)
            k += dx;
        h->key = k;
    } else if (f == ADDRESS || f == IMPORT)
        h->focus = SDL_clamp(f + dy, ADDRESS, IMPORT);
    else if (f == PROFILE) {
        if (dx && cfg->profile_count)
            h->person = SDL_clamp(h->person + dx, 0, cfg->profile_count - 1);
        if (dy > 0)
            h->focus = PLAY;
    } else if (f <= INTERNET) {
        if (dx)
            h->focus = SDL_clamp(f + dx, PLAY, cfg->ps5 ? INTERNET : SETUP);
        if (dy < 0 && cfg->profile_count) {
            h->person = cfg->profile;
            h->focus = PROFILE;
        }
        if (dy > 0)
            h->focus = f == SETTINGS && l->installed_count ? LIBRARY
                       : l->count && f != SETUP            ? GAMES
                                                           : ACCOUNT;
    } else if (f == LIBRARY) {
        if (dy < 0)
            h->focus = SETTINGS;
        if (dy > 0 && l->count)
            h->focus = GAMES;
        if (dx)
            h->focus = ACCOUNT;
    } else if (f == ACCOUNT) {
        if (dx && l->installed_count)
            h->focus = LIBRARY;
        if (dy < 0)
            h->focus = l->count ? SETUP : PLAY;
        if (dy > 0 && l->count)
            h->focus = GAMES;
    } else if (f == GAMES) {
        h->game = SDL_clamp(h->game + dx, 0, l->count - 1);
        if (dy < 0)
            h->focus = h->game >= 4 ? ACCOUNT : h->game >= 2 && l->installed_count ? LIBRARY : PLAY;
    }
}

static bool connect_profile(AppConfig *cfg, const char *path, Home *h)
{
    if (!ui_valid_ipv4(h->address) || !ui_has_keys(cfg)) {
        h->focus = SETUP;
        SDL_strlcpy(h->notice, "Choose Setup to pair this console.", sizeof(h->notice));
        return false;
    }
    if (!save_console(path, h->address, cfg)) {
        SDL_strlcpy(h->notice, "Could not save console settings.", sizeof(h->notice));
        return false;
    }
    ui_reload_cfg(cfg, path);
    return ui_has_keys(cfg) && cfg->host && !strcmp(cfg->host, h->address);
}

static void render_internet(SDL_Renderer *r, bool confirm)
{
    background(r);
    box(r, 254, 171, 1412, 738, 32, PANEL, 255);
    label(r, 332, 247, 1230, 48, WHITE, "Internet Remote Play");
    label(r, 332, 364, 1210, 32, LIME, "Connect to this PS5 through PlayStation Network");
    label(r, 332, 451, 1230, 28, WHITE,
          "To find a route, the TV sends network address checks to Moonlight and Google.");
    label(r, 332, 516, 1230, 28, MUTED, "Only network routing data is sent to these STUN servers.");
    label(r, 332, 578, 1230, 28, MUTED,
          "Your next normal Play or automatic connection stays on the home network.");
    button(r, 332, 722, 446, 82, "Cancel", !confirm);
    button(r, 808, 722, 676, 82, "Allow and connect once", confirm);
}

static int confirm_internet(SDL_Renderer *r)
{
    bool confirm = false;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            SDL_Keycode k = menu_key(e);
            if (e.type == SDL_QUIT || k == SDLK_AC_HOME)
                return -1;
            if (back(k))
                return 0;
            if (k == SDLK_LEFT || k == SDLK_RIGHT)
                confirm = k == SDLK_RIGHT;
            if (ok(k) && !(e.type == SDL_KEYDOWN && e.key.repeat))
                return confirm ? 1 : 0;
        }
        render_internet(r, confirm);
        SDL_RenderPresent(r);
        SDL_Delay(16);
    }
}

UIResult ui_run_registration(SDL_Renderer *r, AppConfig *cfg, const char *path, ChiakiLog *log,
                             const char *notice)
{
    (void)log;
    static bool used;
    Home h = {.person = cfg->profile};
    if (cfg->host)
        SDL_strlcpy(h.address, cfg->host, sizeof(h.address));
    if (notice)
        SDL_strlcpy(h.notice, notice, sizeof(h.notice));
    if (!ui_valid_ipv4(h.address) || !ui_has_keys(cfg))
        h.focus = cfg->profile_count > 1 ? PROFILE : SETUP;
    if (cfg->last_profile_changed)
        strcpy(h.notice, "Profiles changed. Choose who will play.");
    bool pending = !used && cfg->auto_connect && !cfg->last_profile_changed && h.focus == PLAY;
    used |= pending;
    Uint32 deadline = SDL_GetTicks() + cfg->auto_connect_delay_ms;
    Library l = {0};
    library_open(&l, cfg, path);
    UIResult result = UI_RESULT_QUIT;
    cfg->internet_once = false;
    cfg->internet_duid[0] = 0;
    bool suppress = false;
    for (;;) {
        library_update(&l, r, cfg);
        if (h.focus == LOGIN && l.persistent)
            h.focus = PLAY;

        if (!l.installed_count && h.focus == LIBRARY)
            h.focus = PLAY;
        if (!l.count && (h.focus == GAMES || h.focus == START))
            h.focus = PLAY;
        if (h.game >= l.count)
            h.game = 0;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT)
                goto done;
            SDL_Keycode k = menu_key(e);
            if (pending && (e.type == SDL_KEYDOWN || e.type == SDL_CONTROLLERBUTTONDOWN ||
                            e.type == SDL_JOYBUTTONDOWN || e.type == SDL_MOUSEBUTTONDOWN)) {
                pending = false;
                suppress = true;
                strcpy(h.notice, "Auto-connect cancelled.");
                continue;
            }
            if (suppress)
                continue;
            if (k == SDLK_AC_HOME)
                goto done;
            if (!k || (e.type == SDL_KEYDOWN && e.key.repeat && (ok(k) || back(k))))
                continue;
            h.notice[0] = 0;
            if (h.focus == LOGIN || h.focus == START) {
                if (back(k) || ok(k)) {
                    if (l.working || h.focus == LOGIN) {
                        library_close(&l);
                        library_open(&l, cfg, path);
                    } else {
                        l.connect = false;
                        l.message[0] = 0;
                        if (l.installed)
                            library_browse(&l, false, 0, "");
                    }
                    h.focus = PLAY;
                }
                continue;
            }
            if (back(k)) {
                if (h.focus == EDIT)
                    h.focus = ADDRESS;
                else if (h.focus == ADDRESS || h.focus == IMPORT)
                    h.focus = SETUP;
                else
                    goto done;
                continue;
            }
            int dx = (k == SDLK_RIGHT) - (k == SDLK_LEFT), dy = (k == SDLK_DOWN) - (k == SDLK_UP);
            if (dx || dy) {
                move_focus(&h, cfg, &l, dx, dy);
                continue;
            }
            if (h.focus == EDIT) {
                int d = k >= SDLK_0 && k <= SDLK_9         ? k - SDLK_0
                        : k >= SDLK_KP_1 && k <= SDLK_KP_9 ? k - SDLK_KP_1 + 1
                        : k == SDLK_KP_0                   ? 0
                                                           : -1;
                int ch = d >= 0                                    ? '0' + d
                         : k == SDLK_PERIOD || k == SDLK_KP_PERIOD ? '.'
                         : k == SDLK_BACKSPACE                     ? 8
                                                                   : 0;
                if (ok(k)) {
                    if (h.key == 12) {
                        if (ui_valid_ipv4(h.address) && ui_has_keys(cfg)) {
                            if (!save_console(path, h.address, NULL)) {
                                strcpy(h.notice, "Could not save address.");
                                h.focus = ADDRESS;
                                continue;
                            }
                            library_close(&l);
                            ui_reload_cfg(cfg, path);
                            library_open(&l, cfg, path);
                            h.focus = PLAY;
                        } else
                            h.focus = ui_valid_ipv4(h.address) ? IMPORT : ADDRESS;
                        continue;
                    }
                    ch = "123456789.0\b"[h.key];
                }
                size_t n = strlen(h.address);
                if (ch == 8) {
                    if (n)
                        h.address[n - 1] = 0;
                } else if (ch && n < 15) {
                    h.address[n] = ch;
                    h.address[n + 1] = 0;
                }
                continue;
            }
            if (!ok(k))
                continue;
            switch (h.focus) {
            case PLAY:
                if (connect_profile(cfg, path, &h)) {
                    result = UI_RESULT_CONNECT;
                    goto done;
                }
                break;
            case INTERNET: {
                if (!cfg->ps5 || !cfg->psn_refresh_token || !l.signed_in) {
                    strcpy(h.notice, "Sign in to this PS5 profile before using Internet Play.");
                    break;
                }
                if (!l.duid[0]) {
                    strcpy(h.notice,
                           "Match your PS5 on the home network first. Wait for the game list.");
                    break;
                }
                int answer = confirm_internet(r);
                if (answer < 0)
                    goto done;
                if (answer && connect_profile(cfg, path, &h)) {
                    cfg->internet_once = true;
                    SDL_strlcpy(cfg->internet_duid, l.duid, sizeof(cfg->internet_duid));
                    result = UI_RESULT_CONNECT;
                    goto done;
                }
                break;
            }
            case PROFILE:
                library_close(&l);
                config_use_profile(cfg, h.person);
                library_open(&l, cfg, path);
                h.focus = PLAY;
                h.game = 0;
                break;
            case SETTINGS: {
                bool before = cfg->ps5;
                ui_run_settings(r, cfg, path);
                if (before != cfg->ps5) {
                    library_close(&l);
                    library_open(&l, cfg, path);
                }
                break;
            }
            case SETUP: {
                library_close(&l);
                SetupAction action = setup_run(r, cfg, path);
                if (action == SETUP_QUIT)
                    goto done;
                h.focus = action == SETUP_IMPORT ? ADDRESS : SETUP;
                if (action == SETUP_SAVED) {
                    AppConfig next;
                    if (!config_load(&next, path)) {
                        config_free(cfg);
                        *cfg = next;
                        h = (Home){.person = cfg->profile, .focus = PLAY};
                        SDL_strlcpy(h.address, cfg->host ? cfg->host : "", sizeof(h.address));
                        strcpy(h.notice, "Console ready. Choose Play to connect.");
                    } else
                        strcpy(h.notice, "Could not reload the console settings.");
                } else if (action == SETUP_FAILED)
                    strcpy(h.notice, "Could not save the pairing. Existing profiles were kept.");
                library_open(&l, cfg, path);
                break;
            }
            case LIBRARY: {
                int selected = library_grid(r, &l, cfg);
                if (selected == -2)
                    goto done;
                if (selected >= 0 && selected < l.count) {
                    h.game = selected;
                    h.focus = START;
                    library_request(&l, selected);
                } else {
                    h.game = 0;
                    h.focus = LIBRARY;
                }
                break;
            }
            case ADDRESS:
                h.focus = EDIT;
                h.key = 0;
                break;
            case IMPORT: {
                if (!ui_valid_ipv4(h.address)) {
                    strcpy(h.notice, "Enter a valid address first.");
                    h.focus = ADDRESS;
                    break;
                }
                library_close(&l);
                char ini[512];
                ui_build_ini_path(path, ini, sizeof(ini));
                ChiakiImportResult rc = config_try_import_chiaki_ini(ini, path, h.address);
                if (rc == CI_SUCCESS || rc == CI_SUCCESS_NEEDS_HOST) {
                    AppConfig imported;
                    if (!config_load(&imported, path)) {
                        config_free(cfg);
                        *cfg=imported;
                        h.person=cfg->profile;
                        h.focus=PLAY;
                        strcpy(h.notice, "Registration imported.");
                    } else strcpy(h.notice, "Could not load the saved registration.");
                } else
                    strcpy(h.notice, rc == CI_FILE_NOT_FOUND
                                         ? "Copy chiaki-ng-Default.ini to the TV first."
                                     : rc == CI_PARSE_ERROR ? "Invalid registration file."
                                                            : "Unable to save registration.");
                library_open(&l, cfg, path);
                break;
            }
            case ACCOUNT:
                if (!ui_has_keys(cfg)) {
                    h.focus = SETUP;
                    strcpy(h.notice, "Choose Setup to add your first player.");
                    break;
                }
                if (!cfg->ps5) {
                    strcpy(h.notice, "Game history is available for PS5 only.");
                    break;
                }
                if (l.unavailable) {
                    strcpy(h.notice,
                           "Artwork and recent games need PSN sign-in, unavailable in this build.");
                    break;
                }
                if (!l.working) {
                    h.focus = l.persistent ? PLAY : LOGIN;
                    library_request(&l, l.signed_in && !l.persistent ? -4 : -1);
                } else
                    strcpy(h.notice, "Checking console. Please try again in a moment.");
                break;
            case GAMES:
                if (!l.working || l.loading_covers) {
                    h.focus = START;
                    library_request(&l, h.game);
                } else
                    strcpy(h.notice, "Finishing game list…");
                break;
            }
        }
        suppress = false;
        if (l.connect) {
            l.connect = false;
            h.focus = PLAY;
            if (connect_profile(cfg, path, &h)) {
                result = UI_RESULT_CONNECT;
                break;
            }
        }
        if (pending) {
            int left = (Sint32)(deadline - SDL_GetTicks());
            if (left <= 0) {
                pending = false;
                if (connect_profile(cfg, path, &h)) {
                    result = UI_RESULT_CONNECT;
                    break;
                }
            } else
                snprintf(h.notice, sizeof(h.notice),
                         "Connecting in %d s     •     Press any button to cancel",
                         (left + 999) / 1000);
        }
        home_screen(r, cfg, &h, &l);
        SDL_RenderPresent(r);
        SDL_Delay(16);
    }
done:
    library_close(&l);
    return result;
}
