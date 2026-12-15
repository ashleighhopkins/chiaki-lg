#include <assert.h>
#include <string.h>
#include "../src/library_ui.h"
#include "../src/paint.h"

static int searches;
bool library_browse(Library *l, bool installed, int page, const char *filter)
{
    if (l->filter != filter) SDL_strlcpy(l->filter, filter, sizeof(l->filter));
    l->installed = installed;
    l->page = page;
    l->total = !installed ? 1 : *filter ? 3 : 15;
    if (*filter) {
        assert(!strcmp(filter, "A"));
        searches++;
    }
    l->count = SDL_min(GAME_LIMIT, l->total - GAME_LIMIT * page);
    return true;
}

void library_update(Library *l, SDL_Renderer *r, AppConfig *cfg)
{
    (void)l;
    (void)r;
    (void)cfg;
}

static void key(SDL_Keycode k)
{
    SDL_Event event = {.type = SDL_KEYDOWN};
    event.key.keysym.sym = k;
    assert(SDL_PushEvent(&event) == 1);
}

static void controller(int button_id)
{
    SDL_Event event = {.type = SDL_CONTROLLERBUTTONDOWN};
    event.cbutton.button = button_id;
    assert(SDL_PushEvent(&event) == 1);
}

int main(void)
{
    assert(!SDL_Init(SDL_INIT_EVENTS));
    SDL_Surface *canvas = SDL_CreateRGBSurfaceWithFormat(0, 1920, 1080, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Renderer *r = SDL_CreateSoftwareRenderer(canvas);
    assert(r);
    Library l = {.console = "Living room", .installed_count = 15};
    AppConfig cfg = {0};
    const char *titles[] = {"Alpine Circuit", "Afterglow", "Briarwood", "Copper Mine", "Deep Ocean",
                            "Field Day", "First Light", "Frost", "Harbor Run", "Hidden Grove",
                            "Night Drive", "Outpost"};
    for (int i = 0; i < GAME_LIMIT; i++)
        SDL_strlcpy(l.games[i].title, titles[i], sizeof(l.games[i].title));
    library_browse(&l, true, 0, "");
    library_grid_render(r, &l, 3, NULL, 0);
    SDL_RenderPresent(r);
    assert(!SDL_SaveBMP(canvas, "build-webos/library-grid.bmp"));
    library_grid_render(r, &l, -1, "RACE", 39);
    SDL_RenderPresent(r);
    assert(!SDL_SaveBMP(canvas, "build-webos/library-search.bmp"));

    for (int i = 0; i < GAME_LIMIT; i++) key(SDLK_RIGHT);
    key(SDLK_RIGHT);
    key(SDLK_RETURN);
    assert(library_grid(r, &l, &cfg) == 1 && l.installed && l.page == 1);
    controller(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    key(SDLK_LEFT);
    controller(SDL_CONTROLLER_BUTTON_A);
    assert(library_grid(r, &l, &cfg) == 11 && !l.page);
    controller(SDL_CONTROLLER_BUTTON_DPAD_UP);
    controller(SDL_CONTROLLER_BUTTON_A);
    key(SDLK_RETURN);
    key(SDLK_LEFT);
    for (int i = 0; i < 4; i++) key(SDLK_DOWN);
    key(SDLK_RETURN);
    key(SDLK_RETURN);
    assert(library_grid(r, &l, &cfg) == 0 && searches == 1 && !strcmp(l.filter, "A"));
    key(SDLK_UP);
    key(SDLK_RETURN);
    key(1073742094);
    key(403);
    assert(library_grid(r, &l, &cfg) == -1 && !l.installed && !*l.filter);
    SDL_Event quit = {.type = SDL_QUIT};
    assert(SDL_PushEvent(&quit) == 1);
    assert(library_grid(r, &l, &cfg) == -2);
    paint_free();
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(canvas);
    SDL_Quit();
    return 0;
}
