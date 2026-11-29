/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// draw.h on SDL's renderer, which draws the menus, text and touch controls the way they were drawn
// before. On Vulkan, each call goes to vk/draw-vk.c instead.

#include "frontend.h"

#include "draw.h"
#include "app-hooks.h"

#include <stdlib.h>

static bool vulkan;

Uint32 drawWindowFlags(void) {
#ifdef APP_VULKAN
	if (settings.videoDriver == VIDEO_VULKAN) {
		return SDL_WINDOW_VULKAN;
	}
#endif
	return 0;
}

bool drawStart(void) {
#ifdef APP_VULKAN
	vulkan = settings.videoDriver == VIDEO_VULKAN && (SDL_GetWindowFlags(app.window) & SDL_WINDOW_VULKAN) && drawVkStart();
	if (vulkan) {
		return true;
	}
#endif
	recreateRenderer();
	return app.renderer != NULL;
}

void drawStop(void) {
#ifdef APP_VULKAN
	if (vulkan) {
		// Let the emulator's effects free what they made on the device.
		if (appHooks.rendererGoing) {
			appHooks.rendererGoing();
		}
		drawVkStop();
		vulkan = false;
	}
#endif
}

bool drawVulkan(void) {
	return vulkan;
}

void drawSize(int* width, int* height) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkSize(width, height);
		return;
	}
#endif
	if (SDL_GetRendererOutputSize(app.renderer, width, height) != 0) {
		*width = *height = 0;
	}
}

void drawFrameBegin(void) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkFrameBegin();
		return;
	}
#endif
	SDL_SetRenderDrawColor(app.renderer, 0, 0, 0, 255);
	SDL_RenderClear(app.renderer);
}

void drawFrameEnd(void) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkFrameEnd();
		return;
	}
#endif
	SDL_RenderPresent(app.renderer);
}

DrawImage* drawImageMake(int width, int height, enum DrawFormat format, unsigned flags) {
	DrawImage* image = calloc(1, sizeof *image);
	if (!image) {
		return NULL;
	}
	*image = (DrawImage) { NULL, NULL, width, height, format, flags };
#ifdef APP_VULKAN
	if (vulkan) {
		if (!drawVkImageMake(image)) {
			free(image);
			return NULL;
		}
		return image;
	}
#endif
	Uint32 const pixels = format == DRAW_RGB565 ? SDL_PIXELFORMAT_RGB565 : format == DRAW_RGB24 ? SDL_PIXELFORMAT_RGB24 : SDL_PIXELFORMAT_ARGB8888;
	image->sdl = SDL_CreateTexture(app.renderer, pixels, SDL_TEXTUREACCESS_STATIC, width, height);
	if (!image->sdl) {
		free(image);
		return NULL;
	}
	SDL_SetTextureBlendMode(image->sdl, flags & DRAW_BLEND ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
	SDL_SetTextureScaleMode(image->sdl, flags & DRAW_SMOOTH ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
	return image;
}

void drawImageUpload(DrawImage* image, const void* pixels, int pitch) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkImageUpload(image, pixels, pitch);
		return;
	}
#endif
	SDL_UpdateTexture(image->sdl, NULL, pixels, pitch);
}

void drawImageFree(DrawImage* image) {
	if (!image) {
		return;
	}
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkImageFree(image);
	}
#endif
	if (image->sdl) {
		SDL_DestroyTexture(image->sdl);
	}
	free(image);
}

void drawImage(DrawImage* image, const SDL_Rect* from, const SDL_Rect* to, SDL_Color mod) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkImage(image, from, to, mod);
		return;
	}
#endif
	SDL_SetTextureColorMod(image->sdl, mod.r, mod.g, mod.b);
	SDL_SetTextureAlphaMod(image->sdl, mod.a);
	SDL_RenderCopy(app.renderer, image->sdl, from, to);
}

void drawFill(SDL_FRect rect, SDL_Color color) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkFill(rect, color);
		return;
	}
#endif
	SDL_SetRenderDrawBlendMode(app.renderer, SDL_BLENDMODE_BLEND);
	SDL_SetRenderDrawColor(app.renderer, color.r, color.g, color.b, color.a);
	SDL_RenderFillRectF(app.renderer, &rect);
}

void drawGeometry(const SDL_Vertex* vertices, int count, const int* indices, int indexCount) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkGeometry(vertices, count, indices, indexCount);
		return;
	}
#endif
	SDL_SetRenderDrawBlendMode(app.renderer, SDL_BLENDMODE_BLEND);
	SDL_RenderGeometry(app.renderer, NULL, vertices, count, indices, indexCount);
}

void drawClip(const SDL_Rect* clip) {
#ifdef APP_VULKAN
	if (vulkan) {
		drawVkClip(clip);
		return;
	}
#endif
	SDL_RenderSetClipRect(app.renderer, clip);
}
