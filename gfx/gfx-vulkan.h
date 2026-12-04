/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// gfx on Vulkan (gfx/vk). The device is either one of its own (for the app and tests) or a libretro
// frontend's, in which case the picture is handed to the frontend each frame.

#pragma once

#include "gfx.h"

#include <vulkan/vulkan.h>

#include "libretro_vulkan.h"

struct GfxVkOptions {
	// The application name for the instance, for a device of its own.
	const char* application;
	// The folder where built pipelines are kept between runs, or NULL or "" for none.
	const char* cacheDirectory;
	// Turns on Khronos' validation layer if it's installed, with its messages sent to log. Only for a
	// device of its own.
	bool validation;
	// Receives messages (errors and the validation layer's), with user. NULL sends them to stderr.
	void (*log)(void* user, const char* message);
	void* user;
	// Instance extensions to enable besides gfx's own, such as a surface's for a window.
	const char* const* instanceExtensions;
	int instanceExtensionCount;
	// For tests: use render passes even where dynamic rendering would do, descriptor sets instead of
	// push descriptors, and a pipeline for each state where the GPU's dynamic state would share one.
	bool noDynamicRendering, noPushDescriptors, noDynamicState;
	// Creates a window's surface on the instance gfx creates, with user (SDL_Vulkan_CreateSurface, for
	// example, with its instance extensions passed above). The device is then created on a GPU and queue
	// that can present to it, and gets a swapchain (gfxVkSwapchain). NULL for no window.
	VkSurfaceKHR (*surface)(VkInstance instance, void* user);
};

// Creates a device of its own on the best GPU for it: discrete first, then integrated, then any.
GfxDevice* gfxVkCreate(const struct GfxVkOptions* options, char* error, size_t errorSize);

// For a libretro core: what the core gives the frontend after RETRO_ENVIRONMENT_SET_HW_RENDER with
// RETRO_HW_CONTEXT_VULKAN (through RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, when the
// frontend has version 2). It lets the frontend create its device with the features gfx draws better with.
const struct retro_hw_render_context_negotiation_interface_vulkan* gfxVkNegotiation(const VkApplicationInfo* application);
// Creates the device on the frontend's (from RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE), in context_reset.
GfxDevice* gfxVkCreateLibretro(const struct retro_hw_render_interface_vulkan* frontend, const struct GfxVkOptions* options,
                               char* error, size_t errorSize);
// Returns this frame's picture, a target to draw it into (and to sample). There is one for each of the
// frontend's frames in flight, and this waits until the frontend is done with this frame's one.
GfxTexture* gfxVkPicture(GfxDevice* device, int width, int height, enum GfxFormat format);
// Flushes the commands that drew the picture and hands it to the frontend (set_image). Call
// retro_video_refresh_t with RETRO_HW_FRAME_BUFFER_VALID after it.
void gfxVkShow(GfxDevice* device, GfxTexture* picture);

// ---- Windows (devices created with a surface)

// Creates the swapchain, or creates it again, at width by height pixels. It shows each frame at the
// display's refresh (vsync) or as soon as it's drawn. Returns false if it can't be created. The commands
// so far are finished first.
bool gfxVkSwapchain(GfxDevice* device, int width, int height, bool vsync);
// Returns this frame's image to draw into, a target in the surface's format (BGRA8 or RGBA8). Its
// contents are undefined until a pass clears them. Returns NULL when the swapchain must be created again,
// for example because the window changed size.
GfxTexture* gfxVkAcquire(GfxDevice* device);
// Flushes the commands that drew the image and presents it to the window. Returns false when the
// swapchain must be created again.
bool gfxVkPresent(GfxDevice* device);

// ---- An app acting as a libretro frontend, with a core drawing through Vulkan on its device

// Frames in flight. A core's sync indices (from get_sync_index) cycle through this many.
enum { GFX_VK_TURNS = 3 };

// The interface a core is given (RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE's), on the device and its queue.
// - A sync index is a frame, which is a turn from one gfxFlush to the next. When the core is given an
//   index again, the GPU has finished that index's last frame, including the core's work in it.
// - The device's next submission waits for set_image's semaphores, except when the core also gave
//   command buffers with set_command_buffers, which the next submission runs before its own. The turn's
//   last submission signals set_signal_semaphore's semaphore.
// - Each submission ends in a barrier that the core's later work waits behind, so gfx has finished
//   drawing from the core's images before the core draws into them again.
// - The core may make these calls from any of its threads, as long as the device's own thread is
//   waiting for retro_run at the time.
const struct retro_hw_render_interface_vulkan* gfxVkFrontend(GfxDevice* device);
// Returns the core's last set_image image, width by height (as given to retro_video_refresh_t), as a
// texture to draw with until the next call. Its image and view belong to the core. Returns NULL when the
// core hasn't set one.
GfxTexture* gfxVkCorePicture(GfxDevice* device, int width, int height);
// Call before the core's context_destroy. It submits and finishes everything the core gave, and lets go
// of the core's images.
void gfxVkCoreDone(GfxDevice* device);

// Vulkan's own objects, for code that works with them directly.
VkDevice gfxVkDevice(GfxDevice* device);
VkImage gfxVkImage(GfxTexture* texture);
VkImageView gfxVkImageView(GfxTexture* texture);
// The number of validation layer errors so far. Tests fail on any.
int gfxVkValidationErrors(GfxDevice* device);
// The number of pipelines the device has built, for tests and messages. Dynamic state means fewer.
int gfxVkPipelines(GfxDevice* device);
