#include "stream_menu.h"
#include "paint.h"
#include <stdio.h>
#include <math.h>

enum { RESUME, CENTRE, HOME, MICROPHONE, CONTROLLER, DIAGNOSTICS, PLAYERS, DISCONNECT, ROWS };
static const char *const rows[] = {"Resume",     "Control Centre", "Home",    "Microphone",
                                   "Controller", "Stream quality", "Players", "Disconnect"};

void stream_menu_open(StreamMenu *m, bool ps5, bool players)
{
    *m = (StreamMenu){.page = MENU_ROOT, .mic = -1, .ps5 = ps5, .players_enabled = players};
}

static bool visible(const StreamMenu *m, int row)
{
    if (row == PLAYERS)
        return m->players_enabled;
    if (row == CENTRE)
        return m->ps5;
    return true;
}

static StreamCommand leave_page(StreamMenu *m)
{
    if (m->page == MENU_ROOT)
        return MENU_RESUME;
    m->row = m->page == MENU_PAD       ? CONTROLLER
             : m->page == MENU_GRAPH   ? DIAGNOSTICS
             : m->page == MENU_PLAYERS ? PLAYERS
                                       : DISCONNECT;
    m->page = MENU_ROOT;
    return m->dirty ? MENU_SAVE : MENU_NONE;
}

StreamCommand stream_menu_key(StreamMenu *m, AppConfig *cfg, SDL_Keycode key, bool repeat)
{
    const bool ok =
        key == SDLK_RETURN || key == SDLK_KP_ENTER || key == 1073741912 || key == SDLK_SPACE;
    const bool back = key == SDLK_ESCAPE || key == 1073742094 || key == 403 || key == 1073742093;
    if (m->page == MENU_CLOSED || ((ok || back) && repeat))
        return MENU_NONE;
    m->notice[0] = 0;
    if (back)
        return leave_page(m);
    if (m->page == MENU_GRAPH)
        return ok ? MENU_STATS : MENU_NONE;
    int dy = (key == SDLK_DOWN) - (key == SDLK_UP);
    if (dy) {
        int max = m->page == MENU_ROOT ? ROWS - 1 : m->page == MENU_PAD ? 5 : 2;
        int row = m->row + dy;
        while (row >= 0 && row <= max && m->page == MENU_ROOT && !visible(m, row))
            row += dy;
        if (row >= 0 && row <= max)
            m->row = row;
        return MENU_NONE;
    }
    if (m->page == MENU_PAD) {
        if (m->row == 5)
            return ok ? leave_page(m) : MENU_NONE;
        int dir = (key == SDLK_RIGHT) - (key == SDLK_LEFT);
        if (!dir && !ok)
            return MENU_NONE;
        if (m->row == 1)
            cfg->trigger_effects = !cfg->trigger_effects;
        else if (m->row == 4)
            cfg->touchpad_click_only = !cfg->touchpad_click_only;
        else {
            int *value = m->row == 0   ? &cfg->vibration
                         : m->row == 2 ? &cfg->deadzone
                                       : &cfg->brightness;
            int max = m->row == 2 ? 30 : 100, step = m->row == 2 ? 2 : 10;
            *value = ok ? (*value >= max ? 0 : SDL_min(max, *value + step))
                        : SDL_clamp(*value + step * dir, 0, max);
        }
        m->dirty = true;
        return MENU_ADJUST;
    }
    if (!ok)
        return MENU_NONE;
    if (m->page == MENU_END)
        return m->row == 0 ? leave_page(m) : m->row == 1 ? MENU_DISCONNECT : MENU_SLEEP;
    switch (m->row) {
    case RESUME:
        return MENU_RESUME;
    case HOME:
        return MENU_HOME;
    case CENTRE:
        return MENU_CENTRE;
    case MICROPHONE:
        if (m->mic >= 0)
            return MENU_MIC;
        SDL_strlcpy(m->notice, "No controller microphone available.", sizeof(m->notice));
        return MENU_NONE;
    case CONTROLLER:
        m->page = MENU_PAD;
        break;
    case DIAGNOSTICS:
        m->page = MENU_GRAPH;
        break;
    case PLAYERS:
        m->page = MENU_PLAYERS;
        m->row = 0;
        return MENU_SEATS;
    case DISCONNECT:
        m->page = MENU_END;
        break;
    }
    m->row = 0;
    return MENU_NONE;
}

static void option(SDL_Renderer *r, int x, int y, int w, const char *name, const char *value,
                   bool focus)
{
    if (focus)
        box(r, x - 4, y - 4, w + 8, 80, 20, LIME, 255);
    box(r, x, y, w, 72, 16, focus ? INK : PANEL, 255);
    label(r, x + 24, y + 16, w - (value ? 204 : 44), 30, focus ? LIME : WHITE, name);
    if (value)
        label(r, x + w - 175, y + 17, -160, 28, focus ? LIME : MUTED, value);
}

static void graph(SDL_Renderer *r, int x, int y, const char *name, const char *unit,
                  const StatsOverlay *o, int metric, float limit, int tint)
{
    const int w = 506;
    box(r, x, y, w, 140, 18, PANEL, 245);
    label(r, x + 18, y + 10, 292, 25, MUTED, name);
    if (!o->history_count)
        return;
    int last = (o->history_pos + STATS_HISTORY - 1) % STATS_HISTORY;
    float v = o->history[last][metric];
    char value[40] = "Waiting";
    if (v >= 0)
        snprintf(value, sizeof(value), "%.1f %s", v, unit);
    label(r, x + 305, y + 9, -188, 26, WHITE, value);
    for (int i = 0; i < o->history_count; i++) {
        float q = o->history[i][metric];
        if (q > limit)
            limit = q;
    }
    int px = -1, py = 0;
    for (int i = 0; i < o->history_count; i++) {
        int k = (o->history_pos + STATS_HISTORY - o->history_count + i) % STATS_HISTORY;
        float q = o->history[k][metric];
        if (q < 0) {
            px = -1;
            continue;
        }
        int sx = x + w - 18 - (o->history_count - i - 1) * 8;
        int sy = y + 119 - (int)(q * 63 / limit);
        box(r, sx - 2, sy, 5, y + 125 - sy, 0, tint, 58);
        if (px >= 0) {
            SDL_SetRenderDrawColor(r, tint >> 16, tint >> 8, tint, 255);
            for (int j = -1; j <= 1; j++)
                SDL_RenderDrawLine(r, px, py + j, sx, sy + j);
        }
        px = sx;
        py = sy;
    }
}

void stream_menu_render(SDL_Renderer *r, const StreamMenu *m, const AppConfig *cfg,
                        const StatsOverlay *o)
{
    if (m->page == MENU_CLOSED)
        return;
    box(r, 0, 0, 1920, 1080, 0, 0x030a14, 106);
    if (m->page == MENU_GRAPH) {
        box(r, 362, 92, 1196, 896, 36, INK, 247);
        label(r, 436, 141, 960, 44, WHITE, "Stream quality");
        label(r, 436, 216, 1064, 27, MUTED, o->picture);
        graph(r, 436, 282, "Video bitrate", "Mbps", o, 0, 15, LIME);
        graph(r, 974, 282, "Video packet loss", "%", o, 1, 2, 0xffb76b);
        graph(r, 436, 448, "Frame jitter", "ms", o, 2, 8, 0x77cafa);
        graph(r, 974, 448, "Decoder latency", "ms", o, 3, 20, 0xc3a6fc);
        char summary[192];
        snprintf(summary, sizeof(summary),
                 "%.1f fps     •     %u frames repaired     •     %u unrecovered", o->fps, o->repaired,
                 o->unrecovered);
        label(r, 436, 628, 1050, 29, WHITE, summary);
        label(r, 436, 692, 1050, 26, MUTED, o->transport);
        button(r, 436, 785, 540, 78, o->enabled ? "Hide stats during play" : "Show stats during play",
               true);
        label(r, 436, 898, 1070, 25, MUTED, "Last 30 seconds     •     Back to controls");
        return;
    }
    int x = 1164, w = 600;
    box(r, x - 44, 74, w + 88, 932, 34, INK, 245);
    label(r, x, 124, w, 44, WHITE,
          m->page == MENU_PAD   ? "Controller"
          : m->page == MENU_END ? "End session?"
                                : "Remote Play");
    int y = 224;
    if (m->page == MENU_ROOT) {
        for (int i = 0; i < ROWS; i++) {
            if (!visible(m, i))
                continue;
            const char *value = i == MICROPHONE ? (m->mic < 0 ? "Unavailable"
                                                   : m->mic   ? "On"
                                                              : "Muted")
                                                : NULL;
            option(r, x, y, w, rows[i], value, i == m->row);
            y += 84;
        }
    } else if (m->page == MENU_PAD) {
        const char *names[] = {"Vibration", "Adaptive triggers", "Stick dead zone", "Lightbar",
                               "Touchpad", "Return"};
        int vals[] = {cfg->vibration, 0, cfg->deadzone, cfg->brightness, 0, 0};
        for (int i = 0; i < 6; i++) {
            char v[24];
            snprintf(v, sizeof(v), "%d%%", vals[i]);
            option(r, x, y, w, names[i],
                   i == 5   ? NULL
                   : i == 4 ? (cfg->touchpad_click_only ? "Click only" : "Full")
                   : i == 1 ? (cfg->trigger_effects ? "On" : "Off")
                            : v,
                   i == m->row);
            y += 88;
        }
        label(r, x, y + 30, w, 25, MUTED,
              m->row == 4 ? "Click only ignores taps and swipes on all pads."
                          : "← →   Adjust       Back   Save and return");
    } else if (m->page == MENU_END) {
        const char *choices[] = {"Cancel", "Disconnect and leave console on",
                                 "Disconnect and enter rest mode"};
        for (int i = 0; i < 3; i++) {
            option(r, x, y, w, choices[i], NULL, i == m->row);
            y += 91;
        }
    }
    label(r, x, 923, w, 25, m->notice[0] ? LIME : MUTED,
          m->notice[0] ? m->notice : "Game continues while controls are open");
}

SDL_Keycode stream_menu_pointer(StreamMenu *m, int x, int y, bool click)
{
    if (m->page == MENU_CLOSED)
        return click ? SDLK_RETURN : SDLK_UNKNOWN;
    if (m->page == MENU_GRAPH)
        return click && x >= 436 && x < 976 && y >= 785 && y < 863 ? SDLK_RETURN : SDLK_UNKNOWN;
    if (m->page == MENU_PLAYERS || x < 1164 || x >= 1764 || y < 224)
        return SDLK_UNKNOWN;
    int stride = m->page == MENU_ROOT ? 84 : m->page == MENU_PAD ? 88 : 91;
    if ((y - 224) % stride >= 72)
        return SDLK_UNKNOWN;
    int row = (y - 224) / stride;
    if (m->page == MENU_ROOT) {
        int i = 0;
        for (; i < ROWS; i++)
            if (visible(m, i) && row-- == 0)
                break;
        if (i == ROWS)
            return SDLK_UNKNOWN;
        row = i;
    } else if (row >= (m->page == MENU_PAD ? 6 : 3))
        return SDLK_UNKNOWN;
    m->row = row;
    if (!click)
        return SDLK_UNKNOWN;
    if (m->page == MENU_PAD && row < 4 && row != 1 && x >= 1589)
        return x < 1669 ? SDLK_LEFT : SDLK_RIGHT;
    return SDLK_RETURN;
}
