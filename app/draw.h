/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The app's drawing layer. It draws with SDL's renderer (draw.c) or with gfx on Vulkan or OpenGL
// (gfx/draw-gfx.c, built in as APP_GFX when the build has C++). The menus, text, touch controls and the
// picture all go through it. The Video Driver setting picks which one when the app starts, and it falls
// back to SDL's renderer when the GPU can't run gfx. With SDL's renderer, the picture's own code (in
// main.c and the emulator's hooks) draws the way it always did.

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
// Whether gfx is drawing (on Vulkan or OpenGL), and whether it's on Vulkan.
bool drawGfx(void);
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

#ifdef APP_GFX
#include "gfx.h"

// gfx/draw-gfx.c, which draw.c calls into. drawGfxStart starts gfx on Vulkan, or on OpenGL if gl is set.
// On OpenGL, drawGfxCurrent makes its context current again after a core's, and drawGfxGles says
// whether it's GLES.
bool drawGfxStart(bool gl);
void drawGfxCurrent(void);
bool drawGfxGles(void);
void drawGfxStop(void);
void drawGfxSize(int* width, int* height);
void drawGfxFrameBegin(void);
void drawGfxFrameEnd(void);
void drawGfxRestart(void);
bool drawGfxImageMake(DrawImage* image);
void drawGfxImageUpload(DrawImage* image, const void* pixels, int pitch);
void drawGfxImageFree(DrawImage* image);
void drawGfxImage(DrawImage* image, const SDL_Rect* from, const SDL_Rect* to, SDL_Color mod);
void drawGfxFill(SDL_FRect rect, SDL_Color color);
void drawGfxGeometry(const SDL_Vertex* vertices, int count, const int* indices, int indexCount);
void drawGfxClip(const SDL_Rect* clip);
// The picture. drawGfxPicture takes the core's frame as the core gives it (XRGB8888 or RGB565), and
// drawGfxPictureDraw draws it into `to` with the filter.
void drawGfxPicture(const void* pixels, int width, int height, int pitch, bool xrgb);
void drawGfxPictureDraw(SDL_Rect to, int filter);
// For a core drawing with Vulkan on the app's device (see hw.c). drawGfxCoreInterface returns the
// retro_hw_render_interface_vulkan the core is given. drawGfxCoreFrame takes the core's width by height
// frame as the picture, and returns false if the core set no image. drawGfxCoreRead reads the picture
// back as XRGB8888 rows. With keep set it holds on to what it read through for the next call, since
// recording reads every frame. drawGfxCoreDone lets go of the core's images before its context_destroy.
const void* drawGfxCoreInterface(void);
bool drawGfxCoreFrame(int width, int height);
// On OpenGL, takes a GL core's frame as the picture. The frame is width by height of texture, which is
// textureWidth by textureHeight and lives in a context that shares gfx's objects. bottomLeft means the
// bottom row comes first. fence is the one the core put after drawing the frame.
bool drawGfxGlFrame(unsigned texture, int textureWidth, int textureHeight, int width, int height, bool bottomLeft, void* fence);
bool drawGfxCoreRead(void* pixels, bool keep);
void drawGfxCoreDone(void);
// For an emulator's effects on the picture (its pictureDrawGfx hook), drawn in passes of its own:
// - drawGfxEffects ends the window's pass and returns the device, for passes into the effect's own
//   textures.
// - drawGfxPictureTexture returns the picture's texture and size, and whether it's a new picture since
//   the last call. Ghosting should move on once per picture, however often the window is drawn.
// - drawGfxProgram makes a program from the effect's fragment shader (leave info's vertex empty). It
//   draws over a square whose `at` (location 0) runs 0 to 1 from the top left, with a picture's row 0
//   at the top.
// - drawGfxScreen opens the window's pass again, with the square covering `to`, for the last pass.
// - Or drawGfxTexture draws one of the effect's own textures into `to` the way the picture is drawn,
//   with the filter.
GfxDevice* drawGfxEffects(void);
GfxTexture* drawGfxPictureTexture(int* width, int* height, bool* fresh);
GfxProgram* drawGfxProgram(const struct GfxProgramInfo* info);
bool drawGfxScreen(SDL_Rect to);
void drawGfxTexture(GfxTexture* texture, SDL_Rect to, int filter);
#endif
