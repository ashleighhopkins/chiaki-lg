#include "art.h"
#include <stdio.h>
#include <math.h>
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 4096
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image_resize2.h"

static void round_edges(SDL_Surface *s, int radius)
{
    for (int y = 0; y < radius; y++)
        for (int x = 0; x < radius; x++) {
            float dx = radius - x - .5f, dy = radius - y - .5f;
            float opacity = SDL_clamp(radius + .5f - sqrtf(dx * dx + dy * dy), 0.f, 1.f);
            for (int i = 0; i < 4; i++) {
                Uint8 *alpha = (Uint8 *)s->pixels + ((i & 1) ? s->h - 1 - y : y) * s->pitch +
                               ((i & 2) ? s->w - 1 - x : x) * 4 + 3;
                *alpha = (Uint8)(opacity * (*alpha));
            }
        }
}

static SDL_Rect content(unsigned char *data, int w, int h)
{
    int left = w, top = h, right = -1, bottom = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (data[(y * w + x) * 4 + 3] < 18)
                continue;
            left = SDL_min(x, left);
            right = SDL_max(x, right);
            top = SDL_min(y, top);
            bottom = SDL_max(y, bottom);
        }
    }
    return (SDL_Rect){left, top, right - left + 1, bottom - top + 1};
}

SDL_Surface *art_decode(const unsigned char *data, int len, ArtworkKind kind)
{
    int x, y, n;
    if (!data || len < 1 || !stbi_info_from_memory(data, len, &x, &y, &n) || x <= 0 || y <= 0 ||
        x > 4096 || y > 4096 || x * y > 9437184)
        return NULL;
    unsigned char *pixels = stbi_load_from_memory(data, len, &x, &y, &n, 4);
    if (!pixels)
        return NULL;
    SDL_Rect crop = {0, 0, x, y};
    int w = 384, h = 384;
    if (kind == FIGURE || kind == LOGO || kind == HARDWARE) {
        crop = content(pixels, x, y);
        if (crop.w <= 0 || crop.h <= 0) {
            stbi_image_free(pixels);
            return NULL;
        }
        int mw = kind == LOGO ? 332 : kind == HARDWARE ? 166 : 720;
        int mh = kind == LOGO ? 160 : kind == HARDWARE ? 269 : 340;
        double scale = fmin((double)mw / crop.w, (double)mh / crop.h);
        w = SDL_max(1, (int)round(crop.w * scale));
        h = SDL_max(1, (int)round(crop.h * scale));
    } else if (kind == BACKDROP) {
        w = 1712;
        h = 378;
        if (x * h > y * w) {
            crop.w = SDL_max(1, y * w / h);
            crop.x = (x - crop.w) / 2;
        } else {
            crop.h = SDL_max(1, x * h / w);
            crop.y = (y - crop.h) / 2;
        }
    } else if (kind == AVATAR) {
        crop.w = crop.h = SDL_min(x, y);
        crop.x = (x - crop.w) / 2;
        crop.y = (y - crop.h) / 2;
        w = h = 88;
    } else {
        if (x > y)
            h = SDL_max(1, (384 * y + x / 2) / x);
        else
            w = SDL_max(1, (384 * x + y / 2) / y);
    }
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
    if (s && !stbir_resize_uint8_srgb(pixels + 4 * (crop.y * x + crop.x), crop.w, crop.h, 4 * x,
                                      s->pixels, w, h, s->pitch, STBIR_RGBA)) {
        SDL_FreeSurface(s);
        s = NULL;
    }
    stbi_image_free(pixels);
    if (s && kind == AVATAR)
        round_edges(s, 44);
    if (s && kind == COVER)
        round_edges(s, SDL_min(24, SDL_min(w, h) / 2));
    return s;
}

static void place(SDL_Surface *dst, SDL_Surface *src, int cx, int cy)
{
    SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_BLEND);
    SDL_BlitSurface(src, NULL, dst, &(SDL_Rect){cx - src->w / 2, cy - src->h / 2, src->w, src->h});
}

// Compose once on the loader thread so an idle TV only copies a single texture.
SDL_Surface *art_banner(SDL_Surface *bg, SDL_Surface *figure, SDL_Surface *logo)
{
    if (!bg)
        return NULL;
    if (figure)
        place(bg, figure, 1060, 204);
    for (int y = 0; y < bg->h; y++) {
        float t = (float)y / bg->h;
        float bottom = SDL_clamp((t - .48f) / .52f, 0.f, 1.f) * .72f;
        unsigned char *row = (unsigned char *)bg->pixels + y * bg->pitch;
        for (int x = 0; x < bg->w; x++) {
            float edge = SDL_clamp((974.f - x) / 550.f, 0.f, 1.f);
            float shadow = (1.f - bottom) * (1.f - .74f * edge);
            for (int c = 0; c < 3; c++)
                row[4 * x + c] = (Uint8)(row[4 * x + c] * shadow + (10 + c * 4) * (1 - shadow));
            row[4 * x + 3] = 255;
        }
    }
    if (logo)
        place(bg, logo, 1480, 177);
    round_edges(bg, 32);
    return bg;
}

SDL_Texture *art_texture(SDL_Renderer *r, SDL_Surface *s)
{
    if (!s)
        return NULL;
    SDL_Texture *t = SDL_CreateTextureFromSurface(r, s);
    if (t) {
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
#if SDL_VERSION_ATLEAST(2, 0, 12)
        SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
#endif
    }
    return t;
}

SDL_Texture *art_console(SDL_Renderer *r, bool ps5)
{
    char path[256];
    size_t bytes = 0;
    const char *name = ps5 ? "console-ps5.png" : "console-ps4.png";
    snprintf(path, sizeof(path), "/media/developer/apps/usr/palm/applications/org.homebrew.chiaki/%s",
             name);
    unsigned char *data = SDL_LoadFile(path, &bytes);
    if (!data) {
        snprintf(path, sizeof(path), "packaging/%s", name);
        data = SDL_LoadFile(path, &bytes);
    }
    if (!data)
        return NULL;
    SDL_Surface *s = art_decode(data, bytes, HARDWARE);
    SDL_free(data);
    SDL_Texture *result = art_texture(r, s);
    SDL_FreeSurface(s);
    return result;
}
