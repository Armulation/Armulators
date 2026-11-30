/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The device acting as a libretro frontend for a core that draws with Vulkan on it (gfxVkFrontend):
// the interface the core is given, its pictures as textures, and what it asks the device's submissions
// to include, which commands.c picks up as it submits.

#include "vk.h"

#include <stdlib.h>
#include <string.h>

enum { CORE_IMAGES = GFX_VK_TURNS + 1 };

struct CoreImage {
	struct VkTex* texture;
	VkImageView view;
	VkImageLayout layout;
	int width, height;
};

struct VkCore {
	struct retro_hw_render_interface_vulkan interface;
	// Guards what the core's threads set, and is held while that's read or written.
	pthread_mutex_t lock;
	// The last image from set_image and its queue family. Then what the next submission takes: the
	// semaphores from set_image, the buffers from set_command_buffers and the semaphore from
	// set_signal_semaphore. overflowed is set if the core gave more than there's room for.
	struct retro_vulkan_image image;
	bool given;
	uint32_t family;
	VkSemaphore waits[CORE_WAITS];
	int waitCount;
	VkCommandBuffer buffers[CORE_BUFFERS];
	int bufferCount;
	VkSemaphore signal;
	bool overflowed;
	// Textures made from its images as they were drawn, with the latest last, and whether it has been
	// logged that its image's queue family isn't taken over.
	struct CoreImage images[CORE_IMAGES];
	int imageCount;
	bool familyTold;
};

// ---- Interface calls (from any of the core's threads)

static void setImage(void* handle, const struct retro_vulkan_image* image, uint32_t count, const VkSemaphore* semaphores, uint32_t family) {
	struct VkCore* c = ((struct VkDev*) handle)->core;
	pthread_mutex_lock(&c->lock);
	c->image = *image;
	c->given = true;
	c->family = family;
	for (uint32_t i = 0; i < count; ++i) {
		if (c->waitCount < CORE_WAITS) {
			c->waits[c->waitCount++] = semaphores[i];
		} else {
			c->overflowed = true;
		}
	}
	pthread_mutex_unlock(&c->lock);
}

static uint32_t syncIndex(void* handle) {
	return (uint32_t) (((struct VkDev*) handle)->serial % GFX_VK_TURNS);
}

static uint32_t syncIndexMask(void* handle) {
	(void) handle;
	return (1u << GFX_VK_TURNS) - 1;
}

static void setCommandBuffers(void* handle, uint32_t count, const VkCommandBuffer* buffers) {
	struct VkCore* c = ((struct VkDev*) handle)->core;
	pthread_mutex_lock(&c->lock);
	for (uint32_t i = 0; i < count; ++i) {
		if (c->bufferCount < CORE_BUFFERS) {
			c->buffers[c->bufferCount++] = buffers[i];
		} else {
			c->overflowed = true;
		}
	}
	pthread_mutex_unlock(&c->lock);
}

// Waits until the last frame for this sync index is done. That's the turn that had this slot before,
// which the current turn already waited for as it began, so this returns at once unless a frame was
// flushed early.
static void waitSyncIndex(void* handle) {
	struct VkDev* d = handle;
	if (d->serial >= GFX_VK_TURNS) {
		gvkWaitTurn(d, d->serial - GFX_VK_TURNS);
	}
}

static void lockQueue(void* handle) {
	gvkLockQueue(handle);
}

static void unlockQueue(void* handle) {
	gvkUnlockQueue(handle);
}

static void setSignalSemaphore(void* handle, VkSemaphore semaphore) {
	struct VkCore* c = ((struct VkDev*) handle)->core;
	pthread_mutex_lock(&c->lock);
	c->signal = semaphore;
	pthread_mutex_unlock(&c->lock);
}

// ---- The device's side

const struct retro_hw_render_interface_vulkan* gfxVkFrontend(GfxDevice* device) {
	struct VkDev* d = DEV(device);
	if (!d->core) {
		struct VkCore* c = calloc(1, sizeof *c);
		if (!c) {
			gfxFail(device, "out of memory");
			return NULL;
		}
		pthread_mutex_init(&c->lock, NULL);
		c->interface = (struct retro_hw_render_interface_vulkan) {
			.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN,
			.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION,
			.handle = d,
			.instance = d->instance,
			.gpu = d->gpu,
			.device = d->device,
			.get_device_proc_addr = d->vk.GetDeviceProcAddr,
			.get_instance_proc_addr = d->getInstanceProcAddr,
			.queue = d->queue,
			.queue_index = d->family,
			.set_image = setImage,
			.get_sync_index = syncIndex,
			.get_sync_index_mask = syncIndexMask,
			.set_command_buffers = setCommandBuffers,
			.wait_sync_index = waitSyncIndex,
			.lock_queue = lockQueue,
			.unlock_queue = unlockQueue,
			.set_signal_semaphore = setSignalSemaphore,
		};
		d->core = c;
	}
	return &d->core->interface;
}

// Wraps the core's image in a texture. It's sampled in the core's layout, and the image and view are
// left for the core to destroy.
static struct VkTex* wrap(struct VkDev* d, const struct retro_vulkan_image* image, int width, int height) {
	struct VkTex* t = calloc(1, sizeof *t);
	if (!t) {
		gfxFail(&d->base, "out of memory");
		return NULL;
	}
	VkFormat const format = image->create_info.format;
	t->image = image->create_info.image, t->view = image->image_view, t->vkFormat = format;
	t->format = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB ? GFX_FORMAT_BGRA8 : GFX_FORMAT_RGBA8;
	t->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	t->width = width, t->height = height, t->samples = 1, t->usage = GFX_TEXTURE_SAMPLED;
	t->layout = image->image_layout, t->fixed = true, t->owns = 0;
	GVK_LINK(d->textures, t);
	return t;
}

GfxTexture* gfxVkCorePicture(GfxDevice* device, int width, int height) {
	struct VkDev* d = DEV(device);
	struct VkCore* c = d->core;
	if (!c) {
		return NULL;
	}
	pthread_mutex_lock(&c->lock);
	bool const given = c->given;
	struct retro_vulkan_image const image = c->image;
	uint32_t const family = c->family;
	pthread_mutex_unlock(&c->lock);
	if (!given || !image.image_view || width < 1 || height < 1) {
		return NULL;
	}
	// The core is only given one queue, so it would have to release an image from another family first.
	if (family != VK_QUEUE_FAMILY_IGNORED && family != d->family && !c->familyTold) {
		c->familyTold = true;
		gfxLog(device, "the core's picture is of queue family %u, not the queue's (%u): drawn without taking it over", family, d->family);
	}
	int found = -1;
	for (int i = 0; i < c->imageCount && found < 0; ++i) {
		struct CoreImage const* m = &c->images[i];
		if (m->view == image.image_view && m->layout == image.image_layout && m->width == width && m->height == height) {
			found = i;
		}
	}
	if (found < 0) {
		// Replace the texture that has gone longest without being drawn (the one drawn now becomes the
		// latest).
		if (c->imageCount == CORE_IMAGES) {
			gvkDestroyTexture(device, (GfxTexture*) c->images[0].texture);
			memmove(&c->images[0], &c->images[1], (size_t) (CORE_IMAGES - 1) * sizeof c->images[0]);
			--c->imageCount;
		}
		struct VkTex* t = wrap(d, &image, width, height);
		if (!t) {
			return NULL;
		}
		c->images[c->imageCount] = (struct CoreImage) { t, image.image_view, image.image_layout, width, height };
		found = c->imageCount++;
	}
	// Move it to the end, as the latest.
	struct CoreImage const latest = c->images[found];
	memmove(&c->images[found], &c->images[found + 1], (size_t) (c->imageCount - 1 - found) * sizeof c->images[0]);
	c->images[c->imageCount - 1] = latest;
	return (GfxTexture*) latest.texture;
}

void gfxVkCoreDone(GfxDevice* device) {
	struct VkDev* d = DEV(device);
	struct VkCore* c = d->core;
	if (!c) {
		return;
	}
	// This submits what the core asked for, so none of its semaphores is left signaled.
	gvkFinish(device);
	for (int i = 0; i < c->imageCount; ++i) {
		gvkDestroyTexture(device, (GfxTexture*) c->images[i].texture);
	}
	c->imageCount = 0;
	pthread_mutex_lock(&c->lock);
	c->given = false;
	c->waitCount = c->bufferCount = 0;
	c->signal = VK_NULL_HANDLE;
	pthread_mutex_unlock(&c->lock);
	c->familyTold = false;
}

// ---- What commands.c picks up as it submits

void gvkCoreTake(struct VkDev* d, bool last, VkSemaphore* waits, VkPipelineStageFlags* stages, uint32_t* waitCount, VkCommandBuffer* buffers,
                 uint32_t* bufferCount) {
	struct VkCore* c = d->core;
	pthread_mutex_lock(&c->lock);
	// If the core gave command buffers for the frontend to run, nothing of the core's signals its
	// semaphores, so as libretro specifies, they aren't waited for.
	if (!c->bufferCount) {
		for (int i = 0; i < c->waitCount; ++i) {
			waits[*waitCount] = c->waits[i];
			stages[(*waitCount)++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		}
	}
	for (int i = 0; i < c->bufferCount; ++i) {
		buffers[(*bufferCount)++] = c->buffers[i];
	}
	c->waitCount = c->bufferCount = 0;
	if (last && c->signal) {
		if (d->signalCount < 4) {
			d->signals[d->signalCount++] = c->signal;
		} else {
			c->overflowed = true;
		}
		c->signal = VK_NULL_HANDLE;
	}
	bool const overflowed = c->overflowed;
	c->overflowed = false;
	pthread_mutex_unlock(&c->lock);
	if (overflowed) {
		gfxFail(&d->base, "the core gave a frame more semaphores or command buffers than gfx has room for (%d and %d)", CORE_WAITS, CORE_BUFFERS);
	}
}

void gvkCoreFree(struct VkDev* d) {
	if (!d->core) {
		return;
	}
	pthread_mutex_destroy(&d->core->lock);
	free(d->core);
	d->core = NULL;
}
