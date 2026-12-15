#include "setup_flow.h"
#include "pairing_ui.h"
#include "consoles.h"
#include "paint.h"
#include "library_private.h"
#include <openssl/crypto.h>

enum { ADD, CURRENT, SWITCH, MANUAL, RETURN };
static bool existing(const AppConfig *cfg)
{
    return cfg->psn_account_id_b64 && cfg->psn_account_id_b64[0];
}
static bool available(const AppConfig *cfg, int row, int inactive)
{
    return !(row == CURRENT && !existing(cfg)) && !(row == SWITCH && !inactive);
}
static SDL_Keycode choice(SDL_Event *e)
{
    if (e->type == SDL_QUIT)
        return SDLK_AC_HOME;
    if (e->type == SDL_CONTROLLERBUTTONDOWN) {
        switch (e->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_A:
            return SDLK_RETURN;
        case SDL_CONTROLLER_BUTTON_B:
            return SDLK_ESCAPE;
        case SDL_CONTROLLER_BUTTON_DPAD_UP:
            return SDLK_UP;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            return SDLK_DOWN;
        default:
            return SDLK_UNKNOWN;
        }
    }
    if (e->type != SDL_KEYDOWN)
        return SDLK_UNKNOWN;
    SDL_Keycode k = e->key.keysym.sym;
    if (e->key.repeat && k != SDLK_UP && k != SDLK_DOWN)
        return SDLK_UNKNOWN;
    if (k == 1073742094 || k == 403 || k == 1073742093)
        return SDLK_ESCAPE;
    if (k == SDLK_KP_ENTER || k == 1073741912 || k == SDLK_SPACE)
        return SDLK_RETURN;
    return k;
}

void setup_render(SDL_Renderer *r, const AppConfig *cfg, int row, int inactive)
{
    background(r);
    label(r, 210, 170, 1540, 52, WHITE, "Console setup");
    label(r, 210, 267, 1600, 30, MUTED,
          "Add a player with your phone, then enter the link code shown by the console.");
    const char *titles[] = {"Add a player or console", "Pair the current profile", "Switch console",
                            "Address and file import", "Return"};
    int y = 369;
    for (int i = ADD; i <= RETURN; i++) {
        if (!available(cfg, i, inactive))
            continue;
        button(r, 210, y, 715, 87, titles[i], i == row);
        y += 111;
    }
    box(r, 1030, 367, 680, 465, 30, PANEL, 235);
    const char *help[] = {"Sign in with a QR code", "Use the selected PSN profile",
                          "Choose a paired console", "Use an existing Chiaki file",
                          "Back to your games"};
    label(r, 1080, 429, 585, 34, LIME, help[row]);
    if (row == ADD || row == CURRENT) {
        label(r, 1080, 540, 585, 28, WHITE, "On PS5, open Settings → System");
        label(r, 1080, 597, 585, 28, WHITE, "→ Remote Play → Link Device.");
        label(r, 1080, 702, 585, 26, MUTED, "The link code is eight digits.");
    } else if (row == SWITCH) {
        label(r, 1080, 540, 575, 28, WHITE, "Each console keeps its own players.");
    } else if (row == MANUAL) {
        label(r, 1080, 540, 575, 28, WHITE, "Enter an address or import a");
        label(r, 1080, 597, 575, 28, WHITE, "chiaki-ng-Default.ini file.");
    }
}

static int sign_in_thread(void *p)
{
    Worker *w = p;
    bool accepted = sign_in(w);
    SDL_AtomicSet(&w->finished, 1);
    return accepted;
}

// An unpaired account lives only in memory until pairing also succeeds.
static UIResult approve(SDL_Renderer *r, Worker *w)
{
    w->lock = SDL_CreateMutex();
    if (!w->lock)
        return UI_RESULT_QUIT;
    w->adding = true;
    w->needs_name = true;
    report(w, "Preparing code…", "");
    SDL_Thread *thread = SDL_CreateThread(sign_in_thread, "pair-account", w);
    if (!thread)
        return UI_RESULT_QUIT;
    SDL_Texture *image = NULL;
    char code[sizeof(w->code)] = {0}, msg[sizeof(w->message)] = {0};
    UIResult result = UI_RESULT_QUIT;
    int accepted = 0;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            SDL_Keycode k = choice(&e);
            if (k == SDLK_AC_HOME) {
                result = UI_RESULT_ERROR;
                goto out;
            }
            if (k == SDLK_ESCAPE || k == SDLK_RETURN)
                goto out;
        }
        SDL_LockMutex(w->lock);
        if (strcmp(code, w->code)) {
            COPY(code, w->code);
            if (image)
                SDL_DestroyTexture(image);
            image = code[0] ? library_qr(r, code) : NULL;
        }
        COPY(msg, w->message);
        SDL_UnlockMutex(w->lock);
        if (thread && SDL_AtomicGet(&w->finished)) {
            SDL_WaitThread(thread, &accepted);
            thread = NULL;
            if (accepted && w->account[0]) {
                result = UI_RESULT_CONNECT;
                break;
            }
            continue;
        }
        background(r);
        label(r, 146, 250, 936, 52, WHITE, "Add a player");
        label(r, 146, 365, 936, 30, LIME, msg);
        label(r, 146, 450, 936, 28, MUTED, "Use the account you want to pair with the console.");
        if (image)
            SDL_RenderCopy(r, image, NULL, &(SDL_Rect){1152, 234, 592, 592});
        button(r, 146, 632, 326, 86, thread ? "Cancel" : "Return", true);
        SDL_RenderPresent(r);
        SDL_Delay(16);
    }
out:
    if (thread) {
        SDL_AtomicSet(&w->stop, 1);
        SDL_WaitThread(thread, NULL);
    }
    if (image)
        SDL_DestroyTexture(image);
    OPENSSL_cleanse(code, sizeof(code));
    return result;
}

static SetupAction pair(SDL_Renderer *r, const AppConfig *cfg, const char *path, bool add)
{
    Worker *w = calloc(1, sizeof(*w));
    if (!w)
        return SETUP_FAILED;
    COPY(w->path, path);
    SetupAction outcome = SETUP_BACK;
    PairingResult result = {0};
    json_object *session = NULL;
    if (add) {
        if (!sign_in_available()) {
            outcome = SETUP_FAILED;
            goto done;
        }
        UIResult approved = approve(r, w);
        if (approved == UI_RESULT_ERROR)
            outcome = SETUP_QUIT;
        if (approved != UI_RESULT_CONNECT)
            goto done;
    } else {
        COPY(w->account, cfg->psn_account_id_b64);
        const char *label = cfg->profiles[cfg->profile].name;
        COPY(w->online_id, label && *label ? label : "Current player");
    }
    bool known = false;
    for (int i = 0; i < cfg->profile_count; i++) {
        const char *id = cfg->profiles[i].psn_account_id_b64;
        if (id && !strcmp(id, w->account))
            known = true;
    }
    UIResult paired = ui_pair_console(r, w->account, known ? cfg->host : NULL, w->online_id, &result);
    if (paired == UI_RESULT_ERROR)
        outcome = SETUP_QUIT;
    if (paired != UI_RESULT_CONNECT)
        goto done;
    if (add) {
        session = json_object_new_object();
        json_object_object_add(session, "psn_account_id", json_object_new_string(w->account));
        json_object_object_add(session, "psn_refresh_token", json_object_new_string(w->remote));
        if (!seal_session(w, session)) {
            outcome = SETUP_FAILED;
            goto done;
        }
    }
    outcome = consoles_pair(path, &result, w->account, add ? w->online_id : NULL, session)
                  ? SETUP_SAVED
                  : SETUP_FAILED;
done:
    json_object_put(session);
    OPENSSL_cleanse(&result, sizeof(result));
    if (w->lock)
        SDL_DestroyMutex(w->lock);
    OPENSSL_cleanse(w, sizeof(*w));
    free(w);
    return outcome;
}

SetupAction setup_run(SDL_Renderer *r, const AppConfig *cfg, const char *path)
{
    char names[32][128];
    int inactive = consoles_list(path, names, 32), row = ADD, selected = 0;
    bool switching = false;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            SDL_Keycode k = choice(&e);
            if (k == SDLK_AC_HOME)
                return SETUP_QUIT;
            if (k == SDLK_ESCAPE) {
                if (switching) {
                    switching = false;
                    continue;
                }
                return SETUP_BACK;
            }
            int dy = (k == SDLK_DOWN) - (k == SDLK_UP);
            if (switching) {
                if (dy)
                    selected = SDL_clamp(selected + dy, 0, inactive - 1);
                if (k == SDLK_RETURN)
                    return consoles_switch(path, selected) ? SETUP_SAVED : SETUP_FAILED;
                continue;
            }
            if (dy) {
                int next = row + dy;
                while (next >= ADD && next <= RETURN && !available(cfg, next, inactive))
                    next += dy;
                if (next >= ADD && next <= RETURN)
                    row = next;
            }
            if (k != SDLK_RETURN)
                continue;
            switch (row) {
            case ADD:
            case CURRENT:
                return pair(r, cfg, path, row == ADD);
            case SWITCH:
                switching = true;
                break;
            case MANUAL:
                return SETUP_IMPORT;
            default:
                return SETUP_BACK;
            }
        }
        if (!switching)
            setup_render(r, cfg, row, inactive);
        else {
            background(r);
            label(r, 380, 112, 1200, 48, WHITE, "Switch console");
            int first = SDL_max(0, selected - 5);
            for (int i = first; i < inactive && i < first + 6; i++)
                button(r, 380, 240 + (i - first) * 112, 1160, 84, names[i], selected == i);
            label(r, 380, 958, 1200, 28, MUTED, "Back   Cancel");
        }
        SDL_RenderPresent(r);
        SDL_Delay(16);
    }
}
