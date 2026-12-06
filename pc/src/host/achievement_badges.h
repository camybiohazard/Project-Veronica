#pragma once
#include <SDL3/SDL_surface.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Render thread. Starts the download on first use and returns the image once. */
SDL_Surface* achievement_badge_take(unsigned index);

#ifdef __cplusplus
}
#endif
