/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// A window's swapchain, and the queue lock. The lock is a frontend's, or the device's own, which a core
// given the device also takes.

#include "vk.h"

#include <stdlib.h>
#include <string.h>

void gvkLockQueue(struct VkDev* d) {
	if (d->frontend) {
		if (d->frontend->lock_queue) {
			d->frontend->lock_queue(d->frontend->handle);
		}
	} else {
		pthread_mutex_lock(&d->queueLock);
	}
}

void gvkUnlockQueue(struct VkDev* d) {
	if (d->frontend) {
		if (d->frontend->unlock_queue) {
			d->frontend->unlock_queue(d->frontend->handle);
		}
	} else {
		pthread_mutex_unlock(&d->queueLock);
	}
}

// ---- The swapchain

void gvkSwapchainFree(struct VkDev* d) {
	for (uint32_t i = 0; i < d->swapCount; ++i) {
		gvkTextureFree(d, d->swapImages[i]);
		d->swapImages[i] = NULL;
	}
	for (uint32_t i = 0; i < SWAP_IMAGES + 1; ++i) {
		if (d->acquired[i]) {
			d->vk.DestroySemaphore(d->device, d->acquired[i], NULL);
			d->acquired[i] = VK_NULL_HANDLE;
		}
		if (i < SWAP_IMAGES && d->rendered[i]) {
			d->vk.DestroySemaphore(d->device, d->rendered[i], NULL);
			d->rendered[i] = VK_NULL_HANDLE;
		}
	}
	if (d->swapchain) {
		d->vk.DestroySwapchainKHR(d->device, d->swapchain, NULL);
	}
	d->swapchain = VK_NULL_HANDLE;
	d->swapCount = d->acquireNext = 0;
	d->swapAcquired = d->swapTurned = false;
}

static uint32_t clampSize(uint32_t value, uint32_t low, uint32_t high) {
	return value < low ? low : value > high ? high : value;
}

bool gfxVkSwapchain(GfxDevice* device, int width, int height, bool vsync) {
	struct VkDev* d = DEV(device);
	if (!d->surface || !d->vk.CreateSwapchainKHR || !d->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR) {
		gfxFail(device, "a swapchain on a device with no window");
		return false;
	}
	// The GPU owns the images, the semaphores and the old swapchain until the work that used them is done.
	gvkFinish(device);
	VkSurfaceCapabilitiesKHR caps;
	if (d->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(d->gpu, d->surface, &caps) != VK_SUCCESS) {
		gfxFail(device, "the window's surface is gone");
		return false;
	}
	VkExtent2D extent = caps.currentExtent;
	if (extent.width == UINT32_MAX) {
		extent.width = clampSize((uint32_t) (width > 0 ? width : 1), caps.minImageExtent.width, caps.maxImageExtent.width);
		extent.height = clampSize((uint32_t) (height > 0 ? height : 1), caps.minImageExtent.height, caps.maxImageExtent.height);
	}
	if (!extent.width || !extent.height) {
		// The window has been shrunk to nothing, so there's no swapchain until it comes back.
		gvkSwapchainFree(d);
		return false;
	}
	// Pick an 8-bit UNORM format, BGRA first. The picture is drawn as it is, with no sRGB conversion.
	VkSurfaceFormatKHR formats[64];
	uint32_t count = 0;
	d->vk.GetPhysicalDeviceSurfaceFormatsKHR(d->gpu, d->surface, &count, NULL);
	count = count < 64 ? count : 64;
	d->vk.GetPhysicalDeviceSurfaceFormatsKHR(d->gpu, d->surface, &count, formats);
	VkSurfaceFormatKHR chosen = { VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
	for (int pass = 0; pass < 2 && chosen.format == VK_FORMAT_UNDEFINED; ++pass) {
		VkFormat const want = pass ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
		for (uint32_t i = 0; i < count; ++i) {
			if (formats[i].format == want && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
				chosen = formats[i];
			}
		}
	}
	if (chosen.format == VK_FORMAT_UNDEFINED) {
		gfxFail(device, "the window takes no 8-bit RGBA format");
		return false;
	}
	// With vsync, use FIFO, which every Vulkan has. Without it, use mailbox, else immediate, else fall back
	// to FIFO.
	VkPresentModeKHR modes[16];
	uint32_t modeCount = 0;
	d->vk.GetPhysicalDeviceSurfacePresentModesKHR(d->gpu, d->surface, &modeCount, NULL);
	modeCount = modeCount < 16 ? modeCount : 16;
	d->vk.GetPhysicalDeviceSurfacePresentModesKHR(d->gpu, d->surface, &modeCount, modes);
	VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
	for (int want = 0; !vsync && want < 2 && mode == VK_PRESENT_MODE_FIFO_KHR; ++want) {
		for (uint32_t i = 0; i < modeCount; ++i) {
			if (modes[i] == (want ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_MAILBOX_KHR)) {
				mode = modes[i];
			}
		}
	}
	uint32_t images = caps.minImageCount + 1;
	images = caps.maxImageCount && images > caps.maxImageCount ? caps.maxImageCount : images;
	images = images > SWAP_IMAGES ? SWAP_IMAGES : images;
	VkCompositeAlphaFlagBitsKHR const alpha = caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
	                                          : caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
	                                              ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
	                                              : VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
	// Keep the picture as it's drawn, not rotated to the panel. Where the display is rotated from the
	// panel's own orientation (on Android, a portrait panel shown in landscape), the compositor rotates
	// it, as it does for a GL context. Rotating it here instead would mean rotating every draw into the
	// window.
	VkSurfaceTransformFlagBitsKHR const transform =
	    caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
	uint32_t const families[2] = { d->family, d->presentFamily };
	bool const shared = d->family != d->presentFamily;
	VkSwapchainCreateInfoKHR const info = {
		VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, d->surface, images, chosen.format, chosen.colorSpace, extent, 1,
		VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
		shared ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE, shared ? 2u : 0u, families, transform, alpha, mode, VK_TRUE,
		d->swapchain,
	};
	VkSwapchainKHR swapchain = VK_NULL_HANDLE;
	VkResult const made = d->vk.CreateSwapchainKHR(d->device, &info, NULL, &swapchain);
	// Free the old swapchain and its images and semaphores, now that the new one has been made from it.
	gvkSwapchainFree(d);
	if (made != VK_SUCCESS) {
		gfxFail(device, "no swapchain (%d)", (int) made);
		return false;
	}
	d->swapchain = swapchain;
	d->swapTurned = transform != caps.currentTransform;
	// Take every image it made, which can be more than were asked for, because one gfx has no room for
	// could still be the one acquired.
	VkImage list[SWAP_IMAGES];
	count = 0;
	d->vk.GetSwapchainImagesKHR(d->device, swapchain, &count, NULL);
	if (count > SWAP_IMAGES) {
		gvkSwapchainFree(d);
		gfxFail(device, "a swapchain of %u images, more than %d", count, SWAP_IMAGES);
		return false;
	}
	d->vk.GetSwapchainImagesKHR(d->device, swapchain, &count, list);
	VkSemaphoreCreateInfo const semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
	for (uint32_t i = 0; i < count; ++i) {
		struct VkTex* t = calloc(1, sizeof *t);
		VkImageViewCreateInfo const view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, list[i], VK_IMAGE_VIEW_TYPE_2D, chosen.format,
			                                 { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
			                                   VK_COMPONENT_SWIZZLE_IDENTITY },
			                                 { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
		if (!t || d->vk.CreateImageView(d->device, &view, NULL, &t->view) != VK_SUCCESS ||
		    d->vk.CreateSemaphore(d->device, &semaphore, NULL, &d->rendered[i]) != VK_SUCCESS) {
			free(t);
			gvkSwapchainFree(d);
			gfxFail(device, "no swapchain images");
			return false;
		}
		t->image = list[i], t->vkFormat = chosen.format;
		t->format = chosen.format == VK_FORMAT_B8G8R8A8_UNORM ? GFX_FORMAT_BGRA8 : GFX_FORMAT_RGBA8;
		t->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
		t->width = (int) extent.width, t->height = (int) extent.height, t->samples = 1, t->usage = GFX_TEXTURE_TARGET;
		t->layout = VK_IMAGE_LAYOUT_GENERAL, t->owns = OWNS_VIEW;
		d->swapImages[i] = t;
		d->swapCount = i + 1;
	}
	for (uint32_t i = 0; i < count + 1; ++i) {
		if (d->vk.CreateSemaphore(d->device, &semaphore, NULL, &d->acquired[i]) != VK_SUCCESS) {
			gvkSwapchainFree(d);
			gfxFail(device, "no swapchain semaphores");
			return false;
		}
	}
	return true;
}

static void imageBarrier(struct VkDev* d, VkCommandBuffer cb, struct VkTex* t, VkImageLayout from, VkImageLayout to) {
	VkImageMemoryBarrier const b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT,
		                             VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
		                             t->image, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
	d->vk.CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

GfxTexture* gfxVkAcquire(GfxDevice* device) {
	struct VkDev* d = DEV(device);
	if (!d->swapchain || d->lost) {
		return NULL;
	}
	if (d->swapAcquired) {
		return (GfxTexture*) d->swapImages[d->swapIndex];
	}
	VkSemaphore const acquired = d->acquired[d->acquireNext];
	VkResult const r = d->vk.AcquireNextImageKHR(d->device, d->swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &d->swapIndex);
	if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
		return NULL;
	}
	d->acquireNext = (d->acquireNext + 1) % (d->swapCount + 1);
	// The next submission waits for it, since no earlier one has used the image.
	d->waitNext = acquired;
	d->swapAcquired = true;
	// Move it into the general layout, throwing away what it held.
	struct VkTex* t = d->swapImages[d->swapIndex];
	imageBarrier(d, gvkTransfer(d), t, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
	t->used = d->chunk;
	return (GfxTexture*) t;
}

bool gfxVkPresent(GfxDevice* device) {
	struct VkDev* d = DEV(device);
	if (!d->swapAcquired) {
		return false;
	}
	if (d->pass.open) {
		gvkEndPass(device);
	}
	struct VkTex* t = d->swapImages[d->swapIndex];
	imageBarrier(d, gvkTransfer(d), t, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	if (d->signalCount < 4) {
		d->signals[d->signalCount++] = d->rendered[d->swapIndex];
	}
	gvkFlush(device);
	d->swapAcquired = false;
	VkPresentInfoKHR const info = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &d->rendered[d->swapIndex], 1, &d->swapchain, &d->swapIndex, NULL };
	gvkLockQueue(d);
	VkResult const r = d->vk.QueuePresentKHR(d->presentQueue, &info);
	gvkUnlockQueue(d);
	// On Android, suboptimal also means the display is rotated from the swapchain's transform. Since the
	// compositor rotates the picture, as asked, that's no reason to make the swapchain again. A new size
	// comes through the window instead.
	return r == VK_SUCCESS || (r == VK_SUBOPTIMAL_KHR && d->swapTurned);
}
