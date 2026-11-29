/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The app's drawing layer. It draws with SDL's renderer (draw.c) or with gfx on Vulkan (vk/draw-vk.c,
// built in as APP_VULKAN when the build has C++). The menus, text, touch controls and the picture all go
// through it. The Video Driver setting picks which one when the app starts, and Vulkan falls back to
// SDL's renderer when the GPU has none. With SDL's renderer, the picture's own code (in main.c and the
// emulator's hooks) draws the way it always did.

#pragma once

#include <SDL.h>
#include <stdbool.h>

enum DrawFormat { DRAW_ARGB8888, DRAW_RGB565, DRAW_RGB24 };
// Image flags. DRAW_SMOOTH samples smoothly instead of nearest. DRAW_BLEND blends by alpha instead of
// drawing opaque.
enum { DRAW_SMOOTH = 1, DRAW_BLEND = 2 };

// An image, held as a texture of whichever driver is drawing.
typedef struct DrawImage {
	SDL_Texture* sdl;
	struct GfxTexture* gfx;
	int width, height;
	enum DrawFormat format;
	unsigned flags;
} DrawImage;

// drawWindowFlags returns the window flags the chosen driver needs, before the window is made.
// drawStart starts the driver on the window and drawStop ends it.
Uint32 drawWindowFlags(void);
bool drawStart(void);
void drawStop(void);
bool drawVulkan(void);
// The window's size to draw in, in pixels.
void drawSize(int* width, int* height);
// Begins a frame cleared to black, and ends it by showing it.
void drawFrameBegin(void);
void drawFrameEnd(void);

DrawImage* drawImageMake(int width, int height, enum DrawFormat format, unsigned flags);
void drawImageUpload(DrawImage* image, const void* pixels, int pitch);
void drawImageFree(DrawImage* image);
// Draws a rectangle of the image (all of it if from is NULL) into a rectangle of the window, tinted by
// mod. A blended image takes mod's alpha too.
void drawImage(DrawImage* image, const SDL_Rect* from, const SDL_Rect* to, SDL_Color mod);
void drawFill(SDL_FRect rect, SDL_Color color);
// Draws blended triangles of plain color. If indices is NULL, every three vertices make a triangle.
void drawGeometry(const SDL_Vertex* vertices, int count, const int* indices, int indexCount);
// Keeps drawing inside clip, or the whole window if clip is NULL.
void drawClip(const SDL_Rect* clip);

#ifdef APP_VULKAN
#include "gfx.h"

// vk/draw-vk.c, which draw.c calls into.
bool drawVkStart(void);
void drawVkStop(void);
void drawVkSize(int* width, int* height);
void drawVkFrameBegin(void);
void drawVkFrameEnd(void);
void drawVkRestart(void);
bool drawVkImageMake(DrawImage* image);
void drawVkImageUpload(DrawImage* image, const void* pixels, int pitch);
void drawVkImageFree(DrawImage* image);
void drawVkImage(DrawImage* image, const SDL_Rect* from, const SDL_Rect* to, SDL_Color mod);
void drawVkFill(SDL_FRect rect, SDL_Color color);
void drawVkGeometry(const SDL_Vertex* vertices, int count, const int* indices, int indexCount);
void drawVkClip(const SDL_Rect* clip);
// The picture. drawGfxPicture takes the core's frame as the core gives it (XRGB8888 or RGB565), and
// drawGfxPictureDraw draws it into `to` with the filter.
void drawVkPicture(const void* pixels, int width, int height, int pitch, bool xrgb);
void drawVkPictureDraw(SDL_Rect to, int filter);
// For a core drawing with Vulkan on the app's device (see hw.c). drawGfxCoreInterface returns the
// retro_hw_render_interface_vulkan the core is given. drawGfxCoreFrame takes the core's width by height
// frame as the picture, and returns false if the core set no image. drawGfxCoreRead reads the picture
// back as XRGB8888 rows. With keep set it holds on to what it read through for the next call, since
// recording reads every frame. drawGfxCoreDone lets go of the core's images before its context_destroy.
const void* drawVkCoreInterface(void);
bool drawVkCoreFrame(int width, int height);
bool drawVkCoreRead(void* pixels, bool keep);
void drawVkCoreDone(void);
// For an emulator's effects on the picture (its pictureDrawVk hook), drawn in passes of its own:
// - drawVkEffects ends the window's pass and returns the device, for passes into the effect's own
//   textures.
// - drawVkPictureTexture returns the picture's texture and size, and whether it's a new picture since
//   the last call. Ghosting should move on once per picture, however often the window is drawn.
// - drawVkProgram makes a program from the effect's fragment shader (leave info's vertex empty). It
//   draws over a square whose `at` (location 0) runs 0 to 1 from the top left, with a picture's row 0
//   at the top.
// - drawVkScreen opens the window's pass again, with the square covering `to`, for the last pass.
// - Or drawVkTexture draws one of the effect's own textures into `to` the way the picture is drawn,
//   with the filter.
GfxDevice* drawVkEffects(void);
GfxTexture* drawVkPictureTexture(int* width, int* height, bool* fresh);
GfxProgram* drawVkProgram(const struct GfxProgramInfo* info);
bool drawVkScreen(SDL_Rect to);
void drawVkTexture(GfxTexture* texture, SDL_Rect to, int filter);
#endif
