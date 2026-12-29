/* Host test: colour-independent text cache and the estimate-first line wrapping. */
#define _GNU_SOURCE
#include <assert.h>
#include <SDL.h>
#include <SDL_ttf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SDL_PIXELFORMAT_ARGB8888 = 1, SDL_BLENDMODE_NONE = 0 };
typedef enum { SDL_FALSE = 0, SDL_TRUE = 1 } SDL_bool;
typedef uint16_t Uint16;
void SDL_SetTextureColorMod(SDL_Texture *t, int r, int g, int b);
SDL_Surface *SDL_CreateRGBSurfaceWithFormat(int f, int w, int h, int d, int fmt);
void SDL_FillRect(SDL_Surface *s, const SDL_Rect *r, int c);
void SDL_SetSurfaceBlendMode(SDL_Surface *s, int m);
void SDL_BlitSurface(SDL_Surface *s, const SDL_Rect *a, SDL_Surface *d, SDL_Rect *b);
SDL_bool SDL_RenderIsClipEnabled(SDL_Renderer *r);
void SDL_RenderGetClipRect(SDL_Renderer *r, SDL_Rect *c);
void SDL_RenderSetClipRect(SDL_Renderer *r, const SDL_Rect *c);
void TTF_CloseFont(TTF_Font *f);
int TTF_SizeUTF8(TTF_Font *f, const char *s, int *w, int *h);
int TTF_FontHeight(TTF_Font *f);
int TTF_FontLineSkip(TTF_Font *f);
int TTF_FontAscent(TTF_Font *f);
int TTF_GlyphIsProvided(TTF_Font *f, Uint16 cp);

#include "bu_font_cache.c"

static int g_renders, g_measured, g_mod[3];

/* fake font: 'i' narrow, space 8, CJK 24, others 14, and "AV" kerns by -3 */
static int fake_width(const char *s) {
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        g_measured++;
        if ((*p & 0xC0) == 0x80) continue;
        w += *p == 'i' ? 6 : *p == ' ' ? 8 : *p >= 0xC0 ? 24 : 14;
        if (p[0] == 'A' && p[1] == 'V') w -= 3;
    }
    return w;
}
int TTF_SizeUTF8(TTF_Font *f, const char *s, int *w, int *h) { (void)f; if (w) *w = fake_width(s); if (h) *h = 26; return 0; }
TTF_Font *TTF_OpenFont(const char *p, int px) { (void)p; (void)px; return (TTF_Font *)1; }
void TTF_CloseFont(TTF_Font *f) { (void)f; }
int TTF_FontHeight(TTF_Font *f) { (void)f; return 26; }
int TTF_FontLineSkip(TTF_Font *f) { (void)f; return 30; }
int TTF_FontAscent(TTF_Font *f) { (void)f; return 20; }
int TTF_GlyphIsProvided(TTF_Font *f, Uint16 cp) { (void)f; (void)cp; return 1; }
SDL_Surface *TTF_RenderUTF8_Blended(TTF_Font *f, const char *s, SDL_Color c) {
    (void)f;
    assert(c.r == 255 && c.g == 255 && c.b == 255);
    g_renders++;
    SDL_Surface *sf = calloc(1, sizeof(*sf));
    sf->w = fake_width(s);
    sf->h = 26;
    return sf;
}
void SDL_FreeSurface(SDL_Surface *s) { free(s); }
SDL_Texture *SDL_CreateTextureFromSurface(SDL_Renderer *r, SDL_Surface *s) { (void)r; (void)s; return malloc(1); }
void SDL_DestroyTexture(SDL_Texture *t) { free(t); }
void SDL_SetTextureColorMod(SDL_Texture *t, int r, int g, int b) { (void)t; g_mod[0] = r; g_mod[1] = g; g_mod[2] = b; }
int SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *a, const SDL_Rect *b) { (void)r; (void)t; (void)a; (void)b; return 0; }
SDL_Renderer *bu_gfx_renderer(void) { return (SDL_Renderer *)1; }
const char *bu_text_subst(const char *s, char *buf, size_t n) { (void)buf; (void)n; return s; }

/* what wrapping did before: measure the whole line after every character */
static void reference(const char *s, int maxw, char **out, int *count) {
    char cur[512] = "";
    int cl = 0, lastsp = -1;
    *count = 0;
    for (const char *p = s; *p && *count < 32; ) {
        const char *nx = p;
        int cp = u8next(&nx);
        int n = (int)(nx - p);
        if (cp == '\n') { out[(*count)++] = strdup(cur); cl = 0; cur[0] = 0; lastsp = -1; p = nx; continue; }
        memcpy(cur + cl, p, (size_t)n);
        cl += n;
        cur[cl] = 0;
        if (cp == ' ') lastsp = cl - n;
        if (cl > n && fake_width(cur) > maxw) {
            if (lastsp > 0 && lastsp >= cl / 2) {
                out[(*count)++] = strndup(cur, (size_t)lastsp);
                cl -= lastsp + 1;
                memmove(cur, cur + lastsp + 1, (size_t)cl);
                cur[cl] = 0;
            } else {
                out[(*count)++] = strndup(cur, (size_t)(cl - n));
                memcpy(cur, p, (size_t)n);
                cur[n] = 0;
                cl = n;
            }
            lastsp = -1;
        }
        p = nx;
    }
    if (cl > 0 && *count < 32) out[(*count)++] = strdup(cur);
}

int main(void) {
    g_font_px[BU_FONT_M] = 26;
    BuColor red = { 200, 10, 20, 255 }, blue = { 1, 2, 250, 255 }, faint = { 200, 10, 20, 90 };

    assert(bu_draw_text(BU_FONT_M, "title", 0, 0, 0, BU_ALIGN_LEFT, red) > 0);
    assert(g_renders == 1 && g_mod[0] == 200 && g_mod[2] == 20);
    bu_draw_text(BU_FONT_M, "title", 0, 0, 0, BU_ALIGN_LEFT, blue);
    assert(g_renders == 1 && g_mod[0] == 1 && g_mod[2] == 250);   /* same texture, new tint */
    bu_draw_text(BU_FONT_M, "title", 0, 0, 0, BU_ALIGN_LEFT, faint);
    assert(g_renders == 2);                                       /* alpha still keyed */

    static const char *bits[] = { "i", "a", "B", "A", "V", " ", " ", "\n", "\xe4\xb8\xad" };
    srand(7);
    for (int round = 0; round < 3000; round++) {
        char s[400] = "";
        int len = 1 + rand() % 90, maxw = 30 + rand() % 400, nref = 0, skip, fh;
        for (int i = 0; i < len; i++) strcat(s, bits[rand() % 9]);
        char *ref[64], **got = NULL;
        reference(s, maxw, ref, &nref);
        int ngot = wrap_text_lines(BU_FONT_M, s, maxw, 0, &got, &skip, &fh);
        assert(ngot == nref);
        for (int i = 0; i < ngot; i++) {
            assert(strcmp(got[i] ? got[i] : "", ref[i]) == 0);
            free(got[i]);
            free(ref[i]);
        }
        free(got);
    }

    char longline[500];
    memset(longline, 'a', sizeof(longline) - 1);
    longline[sizeof(longline) - 1] = '\0';
    int skip, fh;
    g_measured = 0;
    wrap_text_lines(BU_FONT_M, longline, 600, 0, NULL, &skip, &fh);
    printf("test_font_cache: OK (500-char wrap measured %d bytes)\n", g_measured);
    assert(g_measured < 4000);
    return 0;
}
