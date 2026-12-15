#include <stdbool.h>
#include "paint.h"
#include "art.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include <math.h>

static SDL_Texture *sky, *hardware[2];

void fit_texture(SDL_Renderer *r, SDL_Texture *texture, int x, int y, int width, int height)
{
    int w, h;
    if (!texture || SDL_QueryTexture(texture, NULL, NULL, &w, &h) || w <= 0 || h <= 0)
        return;
    double scale = fmin((double)width / w, (double)height / h);
    int dw = SDL_max(1, (int)round(w * scale)), dh = SDL_max(1, (int)round(h * scale));
    SDL_RenderCopy(r, texture, NULL, &(SDL_Rect){x + (width - dw) / 2, y + (height - dh) / 2, dw, dh});
}
void draw_console(SDL_Renderer *r, bool ps5)
{
    if (!hardware[ps5])
        hardware[ps5] = art_console(r, ps5);
    fit_texture(r, hardware[ps5], 144, 224, 166, 269);
}

static Uint8 opacity = 255;
static stbtt_fontinfo fonts[2];
static void *font_data[2];
typedef struct {
    SDL_Texture *texture;
    int size, width, height, limit;
    char *text;
} Caption;
static Caption captions[96];
static unsigned next;

void paint_free(void)
{
    for (int i = 0; i < 96; i++) {
        if (captions[i].texture)
            SDL_DestroyTexture(captions[i].texture);
        free(captions[i].text);
    }
    memset(captions, 0, sizeof(captions));
    for (int i = 0; i < 2; i++) {
        SDL_free(font_data[i]);
        font_data[i] = NULL;
    }
    for (int i = 0; i < 2; i++) {
        if (hardware[i])
            SDL_DestroyTexture(hardware[i]);
        hardware[i] = NULL;
    }
    if (sky)
        SDL_DestroyTexture(sky);
    sky = NULL;
}

static SDL_Surface *surface(int w, int h)
{
    return SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
}

static void color(SDL_Renderer *r, int c, int a)
{
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, c >> 16, c >> 8, c, a);
}
void box(SDL_Renderer *r, int x, int y, int w, int h, int rad, int c, int a)
{
    color(r, c, a);
    rad = SDL_min(rad, SDL_min(h, w) / 2);
    if (h > 2 * rad)
        SDL_RenderFillRect(r, &(SDL_Rect){x, y + rad, w, h - 2 * rad});
    for (int j = 0; j < rad; j++) {
        float dy = rad - j - 0.5f;
        int dx = rad - (int)roundf(sqrtf(rad * rad - dy * dy));
        SDL_RenderDrawLine(r, x + dx, y + j, x + w - dx - 1, y + j);
        SDL_RenderDrawLine(r, x + dx, y + h - j - 1, x + w - dx - 1, y + h - j - 1);
    }
}

void background(SDL_Renderer *r)
{
    if (!sky) {
        SDL_Surface *s = surface(960, 540);
        if (!s)
            return;
        for (int y = 0; y < 540; y++)
            for (int x = 0; x < 960; x++) {
                float u = x / 960.f, v = y / 540.f;
                float a = fmaxf(0, 1 - 1.4f * u - .85f * (v - .65f) * (v - .65f));
                float b = fmaxf(0, 1 - 1.65f * (1 - u) - 1.35f * v);
                ((Uint32 *)s->pixels)[y * 960 + x] = 0xff000000 | ((int)(14 + 9 * a + 24 * b) << 16) |
                                                     ((int)(22 + 29 * a + 25 * b) << 8) |
                                                     (int)(33 + 40 * a + 2 * b);
            }
        sky = SDL_CreateTextureFromSurface(r, s);
        SDL_FreeSurface(s);
    }
    SDL_RenderCopy(r, sky, NULL, NULL);
    for (int i = 0; i < 16; i++) {
        int x = (i * 571 + 63) % 1920, y = (i * 381 + 69) % 1080, n = (int[]){3, 4, 32, 2}[i % 4];
        color(r, i % 3 ? LIME : 0x82cffa, 13);
        for (int k = 0; k < 6; k++) {
            SDL_Point p[33];
            for (int j = 0; j <= n; j++) {
                double t = j * 6.283185 / n + i * 1.3;
                p[j] = (SDL_Point){x + cos(t) * (39 + k), y + sin(t) * (39 + k)};
            }
            if (n == 2) {
                SDL_RenderDrawLine(r, x - 25 + k, y - 25, x + 25 + k, y + 25);
                SDL_RenderDrawLine(r, x - 25 + k, y + 25, x + 25 + k, y - 25);
            } else
                SDL_RenderDrawLines(r, p, n + 1);
        }
    }
}

static int unicode(const unsigned char **p)
{
    int c = *(*p)++;
    if (c < 128)
        return c;
    int n = c < 192 ? 0 : c < 224 ? 1 : c < 240 ? 2 : 3;
    c &= 63 >> n;
    if (!n)
        return 0xfffd;
    while (n--) {
        if ((**p & 192) != 128)
            return 0xfffd;
        c = (c << 6) | (*(*p)++ & 63);
    }
    return c > 0x10ffff ? 0xfffd : c;
}

static Caption *caption(SDL_Renderer *r, int size, int limit, const char *text)
{
    for (int i = 0; i < 96; i++) {
        Caption *c = captions + i;
        if (c->texture && c->size == size && c->limit == limit && !strcmp(c->text, text))
            return c;
    }
    int f = size >= 32;
    stbtt_fontinfo *font = fonts + f;
    if (!font_data[f]) {
        const char *name = f ? "Inter-SemiBold.ttf" : "Inter-Medium.ttf";
        char path[512];
        snprintf(path, sizeof(path),
                 "/media/developer/apps/usr/palm/applications/org.homebrew.chiaki/%s", name);
        font_data[f] = SDL_LoadFile(path, NULL);
        if (!font_data[f])
            font_data[f] = SDL_LoadFile(name, NULL);
        if (!font_data[f]) {
            snprintf(path, sizeof(path), "third-party/vendor/%s", name);
            font_data[f] = SDL_LoadFile(path, NULL);
        }
        if (!font_data[f])
            return NULL;
        if (!stbtt_InitFont(font, font_data[f], 0)) {
            SDL_free(font_data[f]);
            font_data[f] = NULL;
            return NULL;
        }
    }
    float scale = stbtt_ScaleForMappingEmToPixels(font, size);
    int h = size * 3 / 2;
    SDL_Surface *s = surface(limit, h);
    if (!s)
        return NULL;
    float pen = 2;
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        int ch = unicode(&p), adv, w, gh, dx, dy;
        stbtt_GetCodepointHMetrics(font, ch, &adv, NULL);
        bool end = pen + adv * scale > limit - size && *p && strlen((const char *)p) > 1;
        if (end)
            ch = 0x2026;
        unsigned char *bits = stbtt_GetCodepointBitmap(font, scale, scale, ch, &w, &gh, &dx, &dy);
        int x = roundf(pen) + dx, y = size + dy;
        if (bits)
            for (int j = 0; j < gh; j++)
                for (int i = 0; i < w; i++)
                    if (x + i >= 0 && x + i < limit && y + j >= 0 && y + j < h && bits[j * w + i])
                        ((Uint32 *)s->pixels)[(y + j) * limit + x + i] =
                            0xffffff | ((Uint32)bits[j * w + i] << 24);
        stbtt_FreeBitmap(bits, NULL);
        pen += end ? size : adv * scale;
        if (end)
            break;
    }
    int width = SDL_min(limit, (int)ceilf(pen) + 2);
    SDL_Surface *crop =
        SDL_CreateRGBSurfaceWithFormatFrom(s->pixels, width, h, 32, s->pitch, SDL_PIXELFORMAT_ARGB8888);
    SDL_Texture *t = crop ? SDL_CreateTextureFromSurface(r, crop) : NULL;
    SDL_FreeSurface(crop);
    SDL_FreeSurface(s);
    if (!t)
        return NULL;
    Caption *c = &captions[next++ % 96];
    if (c->texture)
        SDL_DestroyTexture(c->texture);
    free(c->text);
    *c = (Caption){t, size, width, h, limit, strdup(text)};
    if (!c->text) {
        SDL_DestroyTexture(t);
        c->texture = NULL;
        return NULL;
    }
    return c;
}
void label(SDL_Renderer *r, int x, int y, int width, int size, int c, const char *text)
{
    if (!text || !*text || !width)
        return;
    Caption *v = caption(r, size, abs(width), text);
    if (!v)
        return;
    if (width < 0)
        x += (-width - v->width) / 2;
    SDL_SetTextureColorMod(v->texture, c >> 16, c >> 8, c);
    SDL_SetTextureAlphaMod(v->texture, opacity);
    SDL_RenderCopy(r, v->texture, NULL, &(SDL_Rect){x, y, v->width, v->height});
}
void button(SDL_Renderer *r, int x, int y, int w, int h, const char *title, bool focus)
{
    if (focus)
        box(r, x - 5, y - 5, w + 10, h + 10, 23, LIME, 255);
    box(r, x, y, w, h, 18, focus ? INK : TILE, 255);
    label(r, x + 8, y + h / 2 - 20, -(w - 16), 30, focus ? LIME : WHITE, title);
}

void fade_label(SDL_Renderer *r, int x, int y, int width, int size, int c, const char *text,
                float alpha)
{
    opacity = (Uint8)(SDL_clamp(alpha, 0.f, 1.f) * 255);
    label(r, x, y, width, size, c, text);
    opacity = 255;
}
