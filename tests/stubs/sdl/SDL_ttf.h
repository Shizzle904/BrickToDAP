#pragma once
#include <SDL.h>

typedef struct TTF_Font TTF_Font;

TTF_Font *TTF_OpenFont(const char *path, int size);
SDL_Surface *TTF_RenderUTF8_Blended(TTF_Font *f, const char *text, SDL_Color c);
