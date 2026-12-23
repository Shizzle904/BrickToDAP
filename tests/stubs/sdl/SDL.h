/* Just enough SDL for host tests that record drawing calls instead of drawing. */
#pragma once
#include <stdint.h>

typedef struct { uint8_t r, g, b, a; } SDL_Color;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture SDL_Texture;
typedef struct SDL_Window SDL_Window;
typedef struct { int w, h; } SDL_Surface;
typedef struct { int x, y, w, h; } SDL_Rect;

int SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *src, const SDL_Rect *dst);
SDL_Texture *SDL_CreateTextureFromSurface(SDL_Renderer *r, SDL_Surface *s);
void SDL_DestroyTexture(SDL_Texture *t);
void SDL_FreeSurface(SDL_Surface *s);
