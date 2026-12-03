/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Buffers, textures, streams, copies and readbacks, in memory from VMA.

#include "vk.h"

#include <stdlib.h>
#include <string.h>

bool gvkMemoryStart(struct VkDev* d) {
	VmaVulkanFunctions functions = { .vkGetInstanceProcAddr = d->getInstanceProcAddr, .vkGetDeviceProcAddr = d->vk.GetDeviceProcAddr };
	// Use blocks of a 64th of the GPU's largest heap, kept between 8 and 32 MB, instead of VMA's default
	// of 256 MB. An emulator doesn't hold much, and with 256 MB blocks VMA reserved far more than it
	// needed ahead of time (tests/gfx/alloc-bench.c), while 32 MB blocks reserved only a little extra at
	// the cost of a few more allocations. A resource of half a block or more gets memory of its own.
	VkDeviceSize heap = 0;
	for (uint32_t i = 0; i < d->memory.memoryHeapCount; ++i) {
		if ((d->memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && d->memory.memoryHeaps[i].size > heap) {
			heap = d->memory.memoryHeaps[i].size;
		}
	}
	VkDeviceSize const block = heap / 64 < (8 << 20) ? 8 << 20 : heap / 64 > (32 << 20) ? 32 << 20 : heap / 64;
	VmaAllocatorCreateInfo info = {
		.flags = d->memoryBudget && d->apiVersion >= VK_API_VERSION_1_1 ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0,
		.physicalDevice = d->gpu,
		.device = d->device,
		.preferredLargeHeapBlockSize = block,
		.pVulkanFunctions = &functions,
		.instance = d->instance,
		.vulkanApiVersion = d->apiVersion,
	};
	return vmaCreateAllocator(&info, &d->allocator) == VK_SUCCESS;
}

void gvkMemoryFree(struct VkDev* d) {
	for (int f = 0; f < 2; ++f) {
		for (int u = 0; u < 3; ++u) {
			for (int v = 0; v < 3; ++v) {
				if (d->samplers[f][u][v]) {
					d->vk.DestroySampler(d->device, d->samplers[f][u][v], NULL);
				}
			}
		}
	}
	if (d->allocator) {
		vmaDestroyAllocator(d->allocator);
		d->allocator = NULL;
	}
}

bool gvkBufferMake(struct VkDev* d, struct VkBuf* b, VkDeviceSize size, VkBufferUsageFlags usage, int memory) {
	memset(b, 0, sizeof *b);
	VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size ? size : 4, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
	VmaAllocationCreateInfo want = { .usage = VMA_MEMORY_USAGE_AUTO };
	if (memory == MEMORY_UPLOAD) {
		want.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
		want.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	} else if (memory == MEMORY_READBACK) {
		want.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
	}
	VmaAllocationInfo got;
	if (vmaCreateBuffer(d->allocator, &info, &want, &b->buffer, &b->allocation, &got) != VK_SUCCESS) {
		memset(b, 0, sizeof *b);
		return false;
	}
	b->map = got.pMappedData;
	b->size = size;
	return true;
}

void gvkBufferFree(struct VkDev* d, struct VkBuf* b) {
	if (b->buffer) {
		vmaDestroyBuffer(d->allocator, b->buffer, b->allocation);
	}
	memset(b, 0, sizeof *b);
}

// Unbinds an object that's going away from what the next draws use, and forgets what was pushed.
static void forget(struct VkDev* d, const void* object) {
	d->bound.pushedLayout[0] = d->bound.pushedLayout[1] = VK_NULL_HANDLE;
	for (int i = 0; i < GFX_BINDINGS_MAX; ++i) {
		if (d->slots[i].buffer == object || d->slots[i].texture == object) {
			d->slots[i] = (struct Slot) { 0 };
			++d->slotsVersion;
		}
	}
	if (d->vertices.buffer == object) {
		d->vertices = (GfxRef) { 0 };
		d->bound.vertices = false;
	}
	if (d->indices.buffer == object) {
		d->indices = (GfxRef) { 0 };
		d->bound.indices = false;
	}
}

// ---- Buffers and streams

GfxBuffer* gvkCreateBuffer(GfxDevice* device, const struct GfxBufferInfo* info) {
	struct VkDev* d = DEV(device);
	if (!info || !info->size) {
		gfxFail(device, "a buffer of no bytes");
		return NULL;
	}
	VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	usage |= info->usage & GFX_BUFFER_VERTEX ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT : 0;
	usage |= info->usage & GFX_BUFFER_INDEX ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : 0;
	usage |= info->usage & GFX_BUFFER_UNIFORM ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : 0;
	usage |= info->usage & GFX_BUFFER_STORAGE ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0;
	struct VkBuf* b = calloc(1, sizeof *b);
	if (!b || !gvkBufferMake(d, b, info->size, usage, info->memory == GFX_MEMORY_SHARED ? MEMORY_UPLOAD : MEMORY_GPU)) {
		free(b);
		gfxFail(device, "no GPU memory for a buffer of %zu bytes", info->size);
		return NULL;
	}
	GVK_LINK(d->buffers, b);
	return (GfxBuffer*) b;
}

void gvkDestroyBuffer(GfxDevice* device, GfxBuffer* buffer) {
	struct VkDev* d = DEV(device);
	if (buffer) {
		forget(d, buffer);
		GVK_UNLINK(d->buffers, BUF(buffer));
		gvkGarbage(d, GARBAGE_BUFFER, buffer, 0);
	}
}

void* gvkMapBuffer(GfxDevice* device, GfxBuffer* buffer) {
	if (!BUF(buffer)->map) {
		gfxFail(device, "only a GFX_MEMORY_SHARED buffer is mapped");
	}
	return BUF(buffer)->map;
}

void* gvkStream(GfxDevice* device, size_t size, size_t align, GfxRef* ref) {
	struct VkDev* d = DEV(device);
	struct Turn* t = &d->turns[d->turn];
	VkDeviceSize a = align;
	if (!align) {
		VkPhysicalDeviceLimits const* limits = &d->properties.limits;
		a = 16;
		a = limits->minUniformBufferOffsetAlignment > a ? limits->minUniformBufferOffsetAlignment : a;
		a = limits->minStorageBufferOffsetAlignment > a ? limits->minStorageBufferOffsetAlignment : a;
	}
	a = a < 4 ? 4 : a;
	struct VkBuf* s = t->streamCount ? t->streams[t->streamCount - 1] : NULL;
	VkDeviceSize at = s ? (t->streamUsed + a - 1) / a * a : 0;
	if (!s || at + size > s->size) {
		// The first stream is the size the turn last needed, and each later one is twice the last, or the
		// size asked for if that's bigger.
		VkDeviceSize want = s ? s->size * 2 : t->streamWant > STREAM_MIN ? t->streamWant : STREAM_MIN;
		want = want < size ? size : want;
		struct VkBuf** more = realloc(t->streams, (size_t) (t->streamCount + 1) * sizeof *more);
		s = calloc(1, sizeof *s);
		VkBufferUsageFlags const usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
		                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
		if (more) {
			t->streams = more;
		}
		if (!more || !s || !gvkBufferMake(d, s, want, usage, MEMORY_UPLOAD)) {
			free(s);
			gfxFail(device, "no GPU memory for %zu bytes of stream", size);
			return NULL;
		}
		t->streams[t->streamCount++] = s;
		at = 0;
		t->streamUsed = 0;
	}
	t->streamTotal += at + size - t->streamUsed;
	t->streamUsed = at + size;
	*ref = (GfxRef) { (GfxBuffer*) s, at };
	return s->map + at;
}

// Gets a turn's streams ready for its next use, once its work is done. If it needed more than one, the
// largest is kept (the last one, since each is twice the one before) and the others are freed, so the
// stream grows to what turns need and stays there. Allocating and freeing memory turn after turn as
// uploads come and go costs kernel calls and mappings every time. The stream is made smaller again
// after STREAM_QUIET turns that used less than a quarter of it.
void gvkStreamsRenew(struct VkDev* d, struct Turn* t) {
	size_t used = STREAM_MIN;
	while (used < t->streamTotal) {
		used *= 2;
	}
	if (t->streamCount > 1) {
		for (int i = 0; i < t->streamCount - 1; ++i) {
			gvkBufferFree(d, t->streams[i]);
			free(t->streams[i]);
		}
		t->streams[0] = t->streams[t->streamCount - 1];
		t->streamCount = 1;
		t->streamQuiet = 0;
	} else {
		bool const quiet = t->streamCount == 1 && t->streams[0]->size > STREAM_MIN && t->streamTotal * 4 < t->streams[0]->size;
		t->streamQuiet = quiet ? t->streamQuiet + 1 : 0;
	}
	if (t->streamQuiet >= STREAM_QUIET) {
		gvkBufferFree(d, t->streams[0]);
		free(t->streams[0]);
		t->streamCount = 0;
		t->streamWant = used * 2;
		t->streamQuiet = 0;
	}
	t->streamUsed = t->streamTotal = 0;
}

struct GfxMemoryUse gvkMemoryUse(GfxDevice* device) {
	struct VkDev* d = DEV(device);
	VmaBudget budgets[VK_MAX_MEMORY_HEAPS];
	vmaGetHeapBudgets(d->allocator, budgets);
	struct GfxMemoryUse m = { 0, 0, 0 };
	for (uint32_t i = 0; i < d->memory.memoryHeapCount; ++i) {
		if (d->memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
			m.used += (size_t) budgets[i].statistics.allocationBytes;
			m.reserved += (size_t) budgets[i].statistics.blockBytes;
			m.budget += (size_t) budgets[i].budget;
		}
	}
	return m;
}

void gvkUpdateBuffer(GfxDevice* device, GfxBuffer* buffer, size_t offset, const void* data, size_t size) {
	struct VkDev* d = DEV(device);
	struct VkBuf* b = BUF(buffer);
	if (offset + size > b->size || !size) {
		gfxFail(device, "an update outside its buffer");
		return;
	}
	GfxRef from;
	void* p = gvkStream(device, size, 4, &from);
	if (!p) {
		return;
	}
	memcpy(p, data, size);
	VkBufferCopy const copy = { from.offset, offset, size };
	d->vk.CmdCopyBuffer(gvkTransferInto(d, &b->used, &b->early), BUF(from.buffer)->buffer, b->buffer, 1, &copy);
}

void gvkCopyBuffer(GfxDevice* device, GfxRef to, GfxRef from, size_t size) {
	struct VkDev* d = DEV(device);
	if (to.offset + size > BUF(to.buffer)->size || from.offset + size > BUF(from.buffer)->size || !size) {
		gfxFail(device, "a copy outside its buffers");
		return;
	}
	VkCommandBuffer cb = gvkTransfer(d);
	BUF(to.buffer)->used = BUF(from.buffer)->used = d->chunk;
	VkBufferCopy const copy = { from.offset, to.offset, size };
	d->vk.CmdCopyBuffer(cb, BUF(from.buffer)->buffer, BUF(to.buffer)->buffer, 1, &copy);
}

// ---- Textures

static bool formatCan(struct VkDev* d, VkFormat format, VkFormatFeatureFlags want) {
	VkFormatProperties p;
	d->vk.GetPhysicalDeviceFormatProperties(d->gpu, format, &p);
	return (p.optimalTilingFeatures & want) == want;
}

static bool isInteger(enum GfxFormat format) {
	return format == GFX_FORMAT_R16UI || format == GFX_FORMAT_R32UI || format == GFX_FORMAT_RG32UI;
}

struct VkTex* gvkTextureMake(struct VkDev* d, const struct GfxTextureInfo* info) {
	GfxDevice* device = &d->base;
	int const samples = info->samples > 1 ? info->samples : 1;
	unsigned const use = info->usage;
	bool const depth = gfxFormatIsDepth(info->format);
	bool const transient = use & GFX_TEXTURE_TRANSIENT;
	if (info->format <= GFX_FORMAT_NONE || info->format >= GFX_FORMATS) {
		gfxFail(device, "a texture of no format");
		return NULL;
	}
	if (info->width < 1 || info->height < 1 || info->width > d->base.caps.maxTextureSize || info->height > d->base.caps.maxTextureSize ||
	    samples > d->base.caps.maxSamples || (samples & (samples - 1))) {
		gfxFail(device, "a texture of %dx%d with %d samples, which the GPU can't make", info->width, info->height, samples);
		return NULL;
	}
	if (transient && (use & (GFX_TEXTURE_SAMPLED | GFX_TEXTURE_STORAGE) || !(use & GFX_TEXTURE_TARGET))) {
		gfxFail(device, "a transient texture is a target and nothing else");
		return NULL;
	}
	VkFormat const format = d->formats[info->format];
	VkImageUsageFlags usage = transient ? VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT : VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	VkFormatFeatureFlags needs = 0;
	if (use & GFX_TEXTURE_SAMPLED) {
		usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
		needs |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	}
	if (use & GFX_TEXTURE_TARGET) {
		usage |= depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		needs |= depth ? VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
	}
	if (use & GFX_TEXTURE_STORAGE) {
		usage |= VK_IMAGE_USAGE_STORAGE_BIT;
		needs |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	}
	// A target whose draws read it where they draw is also an input attachment, which Adreno still
	// compresses.
	if (use & GFX_TEXTURE_FETCHED) {
		if (!(use & GFX_TEXTURE_TARGET) || depth || samples > 1) {
			gfxFail(device, "a fetched texture is a color target of one sample");
			return NULL;
		}
		usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
	}
	if (!formatCan(d, format, needs)) {
		gfxFail(device, "the GPU's format %d isn't for what the texture is for", (int) format);
		return NULL;
	}
	struct VkTex* t = calloc(1, sizeof *t);
	if (!t) {
		gfxFail(device, "out of memory");
		return NULL;
	}
	VkImageCreateInfo image = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, format, { (uint32_t) info->width, (uint32_t) info->height, 1 },
		                        1, 1, (VkSampleCountFlagBits) samples, VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
		                        VK_IMAGE_LAYOUT_UNDEFINED };
	VmaAllocationCreateInfo want = { .usage = transient ? VMA_MEMORY_USAGE_GPU_LAZILY_ALLOCATED : VMA_MEMORY_USAGE_AUTO };
	VkResult made = vmaCreateImage(d->allocator, &image, &want, &t->image, &t->allocation, NULL);
	if (made != VK_SUCCESS && transient) {
		// No lazily allocated memory, as on a desktop GPU.
		want.usage = VMA_MEMORY_USAGE_AUTO;
		made = vmaCreateImage(d->allocator, &image, &want, &t->image, &t->allocation, NULL);
	}
	if (made != VK_SUCCESS) {
		free(t);
		gfxFail(device, "no GPU memory for a texture of %dx%d", info->width, info->height);
		return NULL;
	}
	t->aspect = !depth ? VK_IMAGE_ASPECT_COLOR_BIT
	            : info->format == GFX_FORMAT_DEPTH_STENCIL ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
	                                                       : VK_IMAGE_ASPECT_DEPTH_BIT;
	VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, t->image, VK_IMAGE_VIEW_TYPE_2D, format,
		                           { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY },
		                           { t->aspect, 0, 1, 0, 1 } };
	if (d->vk.CreateImageView(d->device, &view, NULL, &t->view) != VK_SUCCESS) {
		vmaDestroyImage(d->allocator, t->image, t->allocation);
		free(t);
		gfxFail(device, "no view of a texture");
		return NULL;
	}
	t->vkFormat = format, t->format = info->format;
	t->width = info->width, t->height = info->height, t->samples = samples, t->usage = use;
	t->layout = VK_IMAGE_LAYOUT_UNDEFINED, t->owns = OWNS_IMAGE | OWNS_VIEW;
	GVK_LINK(d->textures, t);

	// Clear its pixels to zero. Vulkan memory comes with whatever it last held, and pixels the renderer
	// reads before drawing them must be the same on every run. A transient texture has no pixels of its
	// own until a pass clears them, and it gets its layout then.
	if (!transient) {
		VkCommandBuffer cb = gvkTransferIntoTexture(d, t);
		VkImageSubresourceRange const all = { t->aspect, 0, 1, 0, 1 };
		if (depth) {
			VkClearDepthStencilValue const far = { 1.0f, 0 };
			d->vk.CmdClearDepthStencilImage(cb, t->image, t->layout, &far, 1, &all);
		} else {
			VkClearColorValue const zero = { { 0, 0, 0, 0 } };
			d->vk.CmdClearColorImage(cb, t->image, t->layout, &zero, 1, &all);
		}
		gvkTransferDone(d, cb, t);
	}
	return t;
}

void gvkTextureFree(struct VkDev* d, struct VkTex* t) {
	GVK_UNLINK(d->textures, t);
	if (t->owns & OWNS_VIEW) {
		d->vk.DestroyImageView(d->device, t->view, NULL);
	}
	if (t->owns & OWNS_IMAGE) {
		vmaDestroyImage(d->allocator, t->image, t->allocation);
	}
	free(t);
}

VkSampler gvkSampler(struct VkDev* d, struct GfxSampler s) {
	int const f = s.filter == GFX_LINEAR, u = s.wrapU <= GFX_MIRROR ? s.wrapU : 0, v = s.wrapV <= GFX_MIRROR ? s.wrapV : 0;
	if (!d->samplers[f][u][v]) {
		static const VkSamplerAddressMode modes[3] = { VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
			                                           VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT };
		VkFilter const filter = f ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		// No limit on the level of detail. gfx's textures have one level, and Mali is slower with a
		// sampler that clamps it (from the validation layer's Arm best practices).
		VkSamplerCreateInfo info = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, filter, filter, VK_SAMPLER_MIPMAP_MODE_NEAREST,
			                         modes[u], modes[v], VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0.0f, VK_FALSE, 1.0f, VK_FALSE,
			                         VK_COMPARE_OP_ALWAYS, 0.0f, VK_LOD_CLAMP_NONE, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE };
		d->vk.CreateSampler(d->device, &info, NULL, &d->samplers[f][u][v]);
	}
	return d->samplers[f][u][v];
}

GfxTexture* gvkCreateTexture(GfxDevice* device, const struct GfxTextureInfo* info) {
	return (GfxTexture*) gvkTextureMake(DEV(device), info);
}

void gvkDestroyTexture(GfxDevice* device, GfxTexture* texture) {
	struct VkDev* d = DEV(device);
	struct VkTex* t = TEX(texture);
	if (!t) {
		return;
	}
	for (int i = 0; d->pass.open && i < ATTACHMENTS; ++i) {
		if (d->pass.textures[i] == t) {
			gvkEndPass(device);
		}
	}
	for (int i = 0; i < PICTURES; ++i) {
		if (d->pictures[i].texture == t) {
			d->pictures[i].texture = NULL;
		}
	}
	forget(d, t);
	gvkForgetPending(d, t);
	gvkForgetView(d, t->view);
	gvkGarbage(d, GARBAGE_TEXTURE, t, 0);
}

// Checks that a rectangle of a color texture can be uploaded, copied or read. If not, it fails with the
// reason and returns false.
static bool colorRect(GfxDevice* device, struct VkTex* t, int x, int y, int width, int height) {
	if (!gfxFormatBytes(t->format) || (t->usage & GFX_TEXTURE_TRANSIENT) || t->samples > 1) {
		gfxFail(device, "only a color texture's pixels are uploaded, copied or read (one sample, not transient)");
		return false;
	}
	if (x < 0 || y < 0 || width < 1 || height < 1 || x + width > t->width || y + height > t->height) {
		gfxFail(device, "a rectangle outside its texture");
		return false;
	}
	return true;
}

void gvkUploadTexture(GfxDevice* device, GfxTexture* texture, int x, int y, int width, int height, const void* pixels, size_t pitch) {
	struct VkDev* d = DEV(device);
	struct VkTex* t = TEX(texture);
	if (!colorRect(device, t, x, y, width, height)) {
		return;
	}
	size_t const row = (size_t) width * (size_t) gfxFormatBytes(t->format);
	pitch = pitch ? pitch : row;
	GfxRef from;
	uint8_t* p = gvkStream(device, row * (size_t) height, 16, &from);
	if (!p) {
		return;
	}
	for (int i = 0; i < height; ++i) {
		memcpy(p + (size_t) i * row, (const uint8_t*) pixels + (size_t) i * pitch, row);
	}
	VkBufferImageCopy const region = { from.offset, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { x, y, 0 }, { (uint32_t) width, (uint32_t) height, 1 } };
	VkCommandBuffer const cb = gvkTransferIntoTexture(d, t);
	d->vk.CmdCopyBufferToImage(cb, BUF(from.buffer)->buffer, t->image, t->layout, 1, &region);
	gvkTransferDone(d, cb, t);
}

// Checks whether a copy can read the texture. A core's image (from gfxVkCorePicture) keeps the layout the
// core gave it, so a copy can only read it if that's a layout copies read in. To copy or read one, draw
// it into one of the device's textures first, as the app's screenshots do.
static bool copiedFrom(GfxDevice* device, const struct VkTex* t) {
	if (t->fixed && t->layout != VK_IMAGE_LAYOUT_GENERAL && t->layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
		gfxFail(device, "a core's image is only sampled: draw it into a texture to copy or read it");
		return false;
	}
	return true;
}

// Puts a copy's two textures in the layouts it reads and writes them in. If both are the same texture,
// it goes in the general layout, which allows both.
static VkCommandBuffer copying(struct VkDev* d, struct VkTex* to, struct VkTex* from) {
	struct VkUse const uses[2] = { { from, gvkLayoutFor(from, to == from ? USE_GENERAL : USE_FROM) },
		                           { to, gvkLayoutFor(to, to == from ? USE_GENERAL : USE_INTO) } };
	return gvkTransferUsing(d, uses, 2);
}

void gvkCopyTexture(GfxDevice* device, GfxTexture* to, int toX, int toY, GfxTexture* from, int fromX, int fromY, int width, int height) {
	struct VkDev* d = DEV(device);
	struct VkTex *a = TEX(to), *b = TEX(from);
	// Depth, and its stencil, is only copied between textures with the same depth format and samples.
	bool const depth = gfxFormatIsDepth(a->format) || gfxFormatIsDepth(b->format);
	if (depth) {
		if (a->format != b->format || a->samples != b->samples || ((a->usage | b->usage) & GFX_TEXTURE_TRANSIENT)) {
			gfxFail(device, "a depth copy between textures of other formats or samples, or transient ones");
			return;
		}
		if (toX < 0 || toY < 0 || fromX < 0 || fromY < 0 || width < 1 || height < 1 || toX + width > a->width || toY + height > a->height ||
		    fromX + width > b->width || fromY + height > b->height) {
			gfxFail(device, "a rectangle outside its texture");
			return;
		}
	} else if (!colorRect(device, a, toX, toY, width, height) || !colorRect(device, b, fromX, fromY, width, height)) {
		return;
	}
	if (gfxFormatBytes(a->format) != gfxFormatBytes(b->format)) {
		gfxFail(device, "a copy between formats of other sizes");
		return;
	}
	if (!copiedFrom(device, b)) {
		return;
	}
	VkCommandBuffer cb = copying(d, a, b);
	VkImageAspectFlags const aspect = depth ? a->aspect : VK_IMAGE_ASPECT_COLOR_BIT;
	VkImageCopy const copy = { { aspect, 0, 0, 1 }, { fromX, fromY, 0 }, { aspect, 0, 0, 1 }, { toX, toY, 0 }, { (uint32_t) width, (uint32_t) height, 1 } };
	d->vk.CmdCopyImage(cb, b->image, b->layout, a->image, a->layout, 1, &copy);
}

void gvkBlitTexture(GfxDevice* device, GfxTexture* to, const int toRect[4], GfxTexture* from, const int fromRect[4], enum GfxFilter filter) {
	struct VkDev* d = DEV(device);
	struct VkTex *a = TEX(to), *b = TEX(from);
	if (!gfxFormatBytes(a->format) || !gfxFormatBytes(b->format) || a->samples > 1 || b->samples > 1 || ((a->usage | b->usage) & GFX_TEXTURE_TRANSIENT)) {
		gfxFail(device, "only color textures of one sample are blitted");
		return;
	}
	VkFormatFeatureFlags const reads = VK_FORMAT_FEATURE_BLIT_SRC_BIT | (filter == GFX_LINEAR ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT : 0);
	if (!formatCan(d, b->vkFormat, reads) || !formatCan(d, a->vkFormat, VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
		gfxFail(device, "the GPU can't blit between these formats");
		return;
	}
	if (!copiedFrom(device, b)) {
		return;
	}
	VkCommandBuffer cb = copying(d, a, b);
	VkImageBlit const blit = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		                       { { fromRect[0], fromRect[1], 0 }, { fromRect[0] + fromRect[2], fromRect[1] + fromRect[3], 1 } },
		                       { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		                       { { toRect[0], toRect[1], 0 }, { toRect[0] + toRect[2], toRect[1] + toRect[3], 1 } } };
	d->vk.CmdBlitImage(cb, b->image, b->layout, a->image, a->layout, 1, &blit,
	                   filter == GFX_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}

void gvkResolveTexture(GfxDevice* device, GfxTexture* to, GfxTexture* from, int x, int y, int width, int height) {
	struct VkDev* d = DEV(device);
	struct VkTex *a = TEX(to), *b = TEX(from);
	if (!gfxFormatBytes(a->format) || a->vkFormat != b->vkFormat || b->samples < 2 || a->samples > 1 || ((a->usage | b->usage) & GFX_TEXTURE_TRANSIENT)) {
		gfxFail(device, "a resolve from a multisampled color texture to one of one sample and its format");
		return;
	}
	if (x < 0 || y < 0 || width < 1 || height < 1 || x + width > a->width || y + height > a->height || x + width > b->width || y + height > b->height) {
		gfxFail(device, "a resolve outside its textures");
		return;
	}
	VkCommandBuffer cb = copying(d, a, b);
	VkImageResolve const region = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { x, y, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { x, y, 0 },
		                            { (uint32_t) width, (uint32_t) height, 1 } };
	d->vk.CmdResolveImage(cb, b->image, b->layout, a->image, a->layout, 1, &region);
}

void gvkClearTexture(GfxDevice* device, GfxTexture* texture, const float value[4]) {
	struct VkDev* d = DEV(device);
	struct VkTex* t = TEX(texture);
	if (t->usage & GFX_TEXTURE_TRANSIENT) {
		gfxFail(device, "a transient texture is cleared by a pass");
		return;
	}
	VkCommandBuffer cb = gvkTransferIntoTexture(d, t);
	VkImageSubresourceRange const all = { t->aspect, 0, 1, 0, 1 };
	if (gfxFormatIsDepth(t->format)) {
		VkClearDepthStencilValue const v = { value[0], (uint32_t) value[1] };
		d->vk.CmdClearDepthStencilImage(cb, t->image, t->layout, &v, 1, &all);
	} else {
		VkClearColorValue v;
		for (int i = 0; i < 4; ++i) {
			if (isInteger(t->format)) {
				v.uint32[i] = (uint32_t) value[i];
			} else {
				v.float32[i] = value[i];
			}
		}
		d->vk.CmdClearColorImage(cb, t->image, t->layout, &v, 1, &all);
	}
	gvkTransferDone(d, cb, t);
}

// ---- Readbacks

GfxReadback* gvkCreateReadback(GfxDevice* device, size_t size) {
	struct VkDev* d = DEV(device);
	struct VkRead* r = calloc(1, sizeof *r);
	if (!r || !size || !gvkBufferMake(d, &r->buffer, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MEMORY_READBACK)) {
		free(r);
		gfxFail(device, "no GPU memory for a readback of %zu bytes", size);
		return NULL;
	}
	GVK_LINK(d->buffers, &r->buffer);
	return (GfxReadback*) r;
}

void gvkDestroyReadback(GfxDevice* device, GfxReadback* readback) {
	struct VkDev* d = DEV(device);
	// A readback's buffer is its first member, so it's destroyed the same way as a buffer.
	if (readback) {
		GVK_UNLINK(d->buffers, &READ(readback)->buffer);
		gvkGarbage(d, GARBAGE_BUFFER, readback, 0);
	}
}

void gvkReadTexture(GfxDevice* device, GfxReadback* readback, GfxTexture* texture, int x, int y, int width, int height) {
	struct VkDev* d = DEV(device);
	struct VkRead* r = READ(readback);
	struct VkTex* t = TEX(texture);
	if (!colorRect(device, t, x, y, width, height)) {
		return;
	}
	if ((VkDeviceSize) width * (VkDeviceSize) height * (VkDeviceSize) gfxFormatBytes(t->format) > r->buffer.size) {
		gfxFail(device, "a readback too small for what it reads");
		return;
	}
	if (!copiedFrom(device, t)) {
		return;
	}
	struct VkUse const use = { t, gvkLayoutFor(t, USE_FROM) };
	VkCommandBuffer cb = gvkTransferUsing(d, &use, 1);
	VkBufferImageCopy const region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { x, y, 0 }, { (uint32_t) width, (uint32_t) height, 1 } };
	d->vk.CmdCopyImageToBuffer(cb, t->image, t->layout, r->buffer.buffer, 1, &region);
	r->serial = d->serial;
}

void gvkReadBuffer(GfxDevice* device, GfxReadback* readback, GfxRef ref, size_t size) {
	struct VkDev* d = DEV(device);
	struct VkRead* r = READ(readback);
	struct VkBuf* b = BUF(ref.buffer);
	if (!size || size > r->buffer.size || ref.offset + size > b->size) {
		gfxFail(device, "a readback outside its buffers");
		return;
	}
	VkCommandBuffer cb = gvkTransfer(d);
	b->used = d->chunk;
	VkBufferCopy const copy = { ref.offset, 0, size };
	d->vk.CmdCopyBuffer(cb, b->buffer, r->buffer.buffer, 1, &copy);
	r->serial = d->serial;
}

const void* gvkReadbackWait(GfxDevice* device, GfxReadback* readback) {
	struct VkDev* d = DEV(device);
	struct VkRead* r = READ(readback);
	if (!r->serial) {
		gfxFail(device, "a readback that read nothing");
		return NULL;
	}
	if (r->serial == d->serial) {
		gvkFlush(device);
	}
	gvkWaitTurn(d, r->serial);
	if (d->lost) {
		return NULL;
	}
	vmaInvalidateAllocation(d->allocator, r->buffer.allocation, 0, VK_WHOLE_SIZE);
	return r->buffer.map;
}
