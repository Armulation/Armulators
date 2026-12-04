/* Copyright (c) 2026 Magnominus
	* SPDX-License-Identifier: GPL-2.0-or-later */

// Vulkan cores render on a device owned by the frontend. Read their images back to the same
// XRGB8888 presentation path as GL, so SDL's menus, screenshots and recording keep working.
// Two download slots can overlap GPU rendering with CPU reads; no swapchain or window surface.
#include "frontend.h"

#ifdef ARMULATORS_APP_VULKAN
#define VK_NO_PROTOTYPES
#include "libretro_vulkan.h"
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <unistd.h>
#include "pixels.h"
#include "../vkgl/vkgl.h"

#define INSTANCE_FUNCTIONS(X) \
	X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) \
 X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceMemoryProperties) X(CreateDevice) X(GetDeviceProcAddr) X(EnumerateDeviceExtensionProperties)
#define DEVICE_FUNCTIONS(X) \
	X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) X(CreateCommandPool) X(DestroyCommandPool) \
	X(AllocateCommandBuffers) X(ResetCommandPool) X(BeginCommandBuffer) X(EndCommandBuffer) \
	X(CreateFence) X(DestroyFence) X(ResetFences) X(WaitForFences) X(QueueSubmit) \
	X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) \
	X(BindBufferMemory) X(MapMemory) X(UnmapMemory) X(InvalidateMappedMemoryRanges) \
	X(CmdPipelineBarrier) X(CmdCopyImageToBuffer)

enum { DOWNLOADS = 2 };
struct Download {
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	VkBuffer buffer;
	VkDeviceMemory memory;
	void* mapped;
	size_t capacity;
	unsigned width, height;
	VkFormat format;
	bool coherent, cached, pending, valid;
	// The hand-over to GL on the GPU: the release signals released, exported as a sync file for GL
	// to wait on; the acquire, with its own pool and fence, waits for GL's copy through acquired.
	VkSemaphore released, acquired;
	VkCommandPool acquirePool;
	VkCommandBuffer acquireCommand;
	VkFence acquireFence;
	bool acquirePending;
};

static struct {
	void* library;
	PFN_vkGetInstanceProcAddr get;
#define FUNCTION(name) PFN_vk##name name;
	INSTANCE_FUNCTIONS(FUNCTION)
	DEVICE_FUNCTIONS(FUNCTION)
#undef FUNCTION
	struct retro_hw_render_callback callback;
	struct retro_hw_render_context_negotiation_interface_vulkan negotiation;
	struct retro_hw_render_interface_vulkan interface;
	bool asked, reset, negotiated, newImage;
	SDL_mutex* mutex;
	struct Download downloads[DOWNLOADS];
	unsigned index, lastSubmitted;
	unsigned imageIndex;
	VkDevice sharingDevice;
	struct VkglSharing sharing;
	struct HwSharedImage shared[DOWNLOADS];
	bool sharingLogged;
	size_t pixelCapacity;
	uint32_t* pixels;
	const struct retro_vulkan_image* image;
	VkSemaphore* waits;
	uint32_t waitCount, sourceFamily;
	unsigned maxWidth, maxHeight;
	PFN_vkCreateSemaphore CreateSemaphore;
	PFN_vkDestroySemaphore DestroySemaphore;
	PFN_vkGetSemaphoreFdKHR GetSemaphoreFdKHR;
	PFN_vkImportSemaphoreFdKHR ImportSemaphoreFdKHR;
	bool gpuHandover, handoverLogged;
} v;

static void lockQueue(void* handle) { SDL_LockMutex(v.mutex); }
static void unlockQueue(void* handle) { SDL_UnlockMutex(v.mutex); }
static uint32_t syncIndex(void* handle) { return v.index; }
static uint32_t syncMask(void* handle) { return (1u << DOWNLOADS) - 1; }
static bool waitDownload(struct Download* slot) {
	if (!slot->pending) return true;
	if (v.WaitForFences(v.interface.device, 1, &slot->fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;
	slot->pending = false;
	return true;
}
// The core may recycle this image only once its GPU copy has finished. CPU reads
// use a separate buffer and can overlap rendering into the next image.
static void waitSync(void* handle) { waitDownload(&v.downloads[v.index]); }

static void setImage(void* handle, const struct retro_vulkan_image* image, uint32_t count,
		const VkSemaphore* semaphores, uint32_t family) {
	v.image = NULL;
	v.waitCount = 0;
	free(v.waits); v.waits = NULL;
	if (count) {
		if (!semaphores || !(v.waits = malloc((size_t) count * sizeof *v.waits))) return;
		memcpy(v.waits, semaphores, (size_t) count * sizeof *v.waits);
	}
	v.image = image; v.waitCount = count; v.sourceFamily = family; v.newImage = image != NULL;
	v.imageIndex = v.index;
}

static void sharedImage(void* handle, unsigned index, const struct VkglSharedImage* image) {
	if (index >= DOWNLOADS) return;
	v.shared[index] = (struct HwSharedImage) { (uint64_t) image->image, image->fd, image->width, image->height, image->offset, image->pitch, image->serial };
}

bool hwVulkanAsk(struct retro_hw_render_callback* callback) {
	if (!callback || callback->context_type != RETRO_HW_CONTEXT_VULKAN) return false;
	v.callback = *callback;
	v.asked = true;
	return true;
}

bool hwVulkanEnvironment(unsigned command, void* data) {
	if (!data) return false;
	switch (command) {
	case ARMULATORS_ENVIRONMENT_VULKAN_SHARING:
		if (!hwSharedReady() || v.interface.device != v.sharingDevice) return false;
		*(const struct VkglSharing**) data = &v.sharing;
		return true;
	case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT: {
		struct retro_hw_render_context_negotiation_interface* support = data;
		if (support->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN) return false;
		support->interface_version = 2;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE: {
		const struct retro_hw_render_context_negotiation_interface_vulkan* n = data;
		if (!v.asked || n->interface_type != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN || n->interface_version != 2) return false;
		v.negotiation = *n;
		return true;
	}
	case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
		if (!v.interface.device) return false;
		*(const struct retro_hw_render_interface_vulkan**) data = &v.interface;
		return true;
	}
	return false;
}

bool hwVulkanRunning(void) { return v.interface.device != VK_NULL_HANDLE; }

static void dropBuffer(struct Download* slot) {
	VkDevice device = v.interface.device;
	if (slot->mapped) v.UnmapMemory(device, slot->memory);
	if (slot->buffer) v.DestroyBuffer(device, slot->buffer, NULL);
	if (slot->memory) v.FreeMemory(device, slot->memory, NULL);
	slot->mapped = NULL; slot->buffer = VK_NULL_HANDLE; slot->memory = VK_NULL_HANDLE; slot->capacity = 0;
	slot->valid = false;
}

void hwVulkanStop(void) {
	if (v.interface.device) {
		// Stop the core's worker before destroying anything it can submit work to.
		if (v.reset && v.callback.context_destroy) v.callback.context_destroy();
		if (v.DeviceWaitIdle) v.DeviceWaitIdle(v.interface.device);
		hwSharedStop();
		for (unsigned i = 0; i < DOWNLOADS; i++) {
			struct Download* slot = &v.downloads[i];
			dropBuffer(slot);
			if (slot->fence) v.DestroyFence(v.interface.device, slot->fence, NULL);
			if (slot->pool) v.DestroyCommandPool(v.interface.device, slot->pool, NULL);
			if (slot->acquireFence) v.DestroyFence(v.interface.device, slot->acquireFence, NULL);
			if (slot->acquirePool) v.DestroyCommandPool(v.interface.device, slot->acquirePool, NULL);
			if (slot->released && v.DestroySemaphore) v.DestroySemaphore(v.interface.device, slot->released, NULL);
			if (slot->acquired && v.DestroySemaphore) v.DestroySemaphore(v.interface.device, slot->acquired, NULL);
		}
		if (v.negotiated && v.negotiation.destroy_device) v.negotiation.destroy_device();
		if (v.DestroyDevice) v.DestroyDevice(v.interface.device, NULL);
	}
	if (v.interface.instance && v.DestroyInstance) v.DestroyInstance(v.interface.instance, NULL);
	if (v.library) SDL_UnloadObject(v.library);
	if (v.mutex) SDL_DestroyMutex(v.mutex);
	free(v.pixels); free(v.waits);
	memset(&v, 0, sizeof v);
}

static VkDevice createDevice(VkPhysicalDevice gpu, void* opaque, const VkDeviceCreateInfo* info) {
	VkDevice device = VK_NULL_HANDLE;
	const char* wanted[] = { "VK_KHR_external_memory", "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
		"VK_KHR_dedicated_allocation", "VK_KHR_get_memory_requirements2", "VK_EXT_queue_family_foreign" };
	// For drivers that import dma-bufs but don't export them: vkgl then imports a linear image with an
	// explicit DRM modifier (VK_KHR_image_format_list is the modifier extension's own need below 1.2).
	// VK_KHR_external_semaphore_fd: the hand-over's sync files (hwVulkanPresent).
	const char* optional[] = { "VK_EXT_image_drm_format_modifier", "VK_KHR_image_format_list", "VK_KHR_external_semaphore",
		"VK_KHR_external_semaphore_fd" };
	bool optionalFound[sizeof optional / sizeof *optional] = { false };
	uint32_t count = 0;
	bool supported = v.EnumerateDeviceExtensionProperties(gpu, NULL, &count, NULL) == VK_SUCCESS;
	VkExtensionProperties* available = supported ? calloc(count, sizeof *available) : NULL;
	supported = available && v.EnumerateDeviceExtensionProperties(gpu, NULL, &count, available) == VK_SUCCESS;
	for (unsigned k = 0; supported && k < sizeof wanted / sizeof *wanted; k++) {
		bool found = false;
		for (unsigned i = 0; i < count; i++) found |= !strcmp(wanted[k], available[i].extensionName);
		supported &= found;
	}
	for (unsigned k = 0; supported && k < sizeof optional / sizeof *optional; k++) {
		for (unsigned i = 0; i < count; i++) optionalFound[k] |= !strcmp(optional[k], available[i].extensionName);
	}
	free(available);
	const char** extensions = supported ? calloc(info->enabledExtensionCount + sizeof wanted / sizeof *wanted + sizeof optional / sizeof *optional, sizeof *extensions) : NULL;
	VkDeviceCreateInfo extra = *info;
	uint32_t withoutOptional = 0;
	if (extensions) {
		for (unsigned i = 0; i < info->enabledExtensionCount; i++) extensions[i] = info->ppEnabledExtensionNames[i];
		for (unsigned k = 0; k < sizeof wanted / sizeof *wanted; k++) {
			bool found = false;
			for (unsigned i = 0; i < extra.enabledExtensionCount; i++) found |= !strcmp(wanted[k], extensions[i]);
			if (!found) extensions[extra.enabledExtensionCount++] = wanted[k];
		}
		withoutOptional = extra.enabledExtensionCount;
		for (unsigned k = 0; k < sizeof optional / sizeof *optional; k++) {
			bool found = !optionalFound[k];
			for (unsigned i = 0; i < extra.enabledExtensionCount; i++) found |= !strcmp(optional[k], extensions[i]);
			if (!found) extensions[extra.enabledExtensionCount++] = optional[k];
		}
		extra.ppEnabledExtensionNames = extensions;
	}
	VkResult result = v.CreateDevice(gpu, &extra, NULL, &device);
	if (result != VK_SUCCESS && extensions && extra.enabledExtensionCount > withoutOptional) {
		extra.enabledExtensionCount = withoutOptional;
		result = v.CreateDevice(gpu, &extra, NULL, &device);
	}
	if (result == VK_SUCCESS && extensions) v.sharingDevice = device;
	else if (result != VK_SUCCESS && extensions) result = v.CreateDevice(gpu, info, NULL, &device);
	free(extensions);
	if (result != VK_SUCCESS) return VK_NULL_HANDLE;
	return device;
}

static VkInstance createInstance(void* opaque, const VkInstanceCreateInfo* info) {
	PFN_vkCreateInstance create = (PFN_vkCreateInstance) v.get(VK_NULL_HANDLE, "vkCreateInstance");
	VkInstance instance = VK_NULL_HANDLE;
	if (!create || create(info, NULL, &instance) != VK_SUCCESS) return VK_NULL_HANDLE;
	return instance;
}

static bool defaultDevice(struct retro_vulkan_context* context) {
	uint32_t count = 0;
	if (v.EnumeratePhysicalDevices(v.interface.instance, &count, NULL) != VK_SUCCESS || !count) return false;
	VkPhysicalDevice* gpus = calloc(count, sizeof *gpus);
	if (!gpus) return false;
	bool found = false;
	if (v.EnumeratePhysicalDevices(v.interface.instance, &count, gpus) == VK_SUCCESS) {
		for (uint32_t i = 0; i < count && !found; i++) {
			uint32_t n = 0;
			v.GetPhysicalDeviceQueueFamilyProperties(gpus[i], &n, NULL);
			VkQueueFamilyProperties* families = calloc(n, sizeof *families);
			if (!families) continue;
			v.GetPhysicalDeviceQueueFamilyProperties(gpus[i], &n, families);
			for (uint32_t k = 0; k < n && !found; k++) {
				if ((families[k].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) !=
								(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) continue;
				const float priority = 1;
				VkDeviceQueueCreateInfo queue = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = k,
					.queueCount = 1, .pQueuePriorities = &priority };
				VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue };
				context->device = createDevice(gpus[i], NULL, &info);
				if (context->device) { context->gpu = gpus[i]; context->queue_family_index = k; found = true; }
			}
			free(families);
		}
	}
	free(gpus);
	return found;
}

// The hand-over to GL on the GPU (hwVulkanPresent): each slot's semaphores and the acquire's own
// pool, command buffer and fence. Without them (or with ARMULATORS_CPU_HANDOVER set) the hand-over
// waits on the CPU as before.
static void setupHandover(VkDevice device, uint32_t family) {
	if (getenv("ARMULATORS_CPU_HANDOVER")) return;
	v.CreateSemaphore = (PFN_vkCreateSemaphore) v.GetDeviceProcAddr(device, "vkCreateSemaphore");
	v.DestroySemaphore = (PFN_vkDestroySemaphore) v.GetDeviceProcAddr(device, "vkDestroySemaphore");
	v.GetSemaphoreFdKHR = (PFN_vkGetSemaphoreFdKHR) v.GetDeviceProcAddr(device, "vkGetSemaphoreFdKHR");
	v.ImportSemaphoreFdKHR = (PFN_vkImportSemaphoreFdKHR) v.GetDeviceProcAddr(device, "vkImportSemaphoreFdKHR");
	if (!v.CreateSemaphore || !v.DestroySemaphore || !v.GetSemaphoreFdKHR || !v.ImportSemaphoreFdKHR) return;
	for (unsigned i = 0; i < DOWNLOADS; i++) {
		struct Download* slot = &v.downloads[i];
		VkExportSemaphoreCreateInfo exported = { .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
			.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
		VkSemaphoreCreateInfo exportable = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &exported };
		VkSemaphoreCreateInfo plain = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
			.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT };
		VkFenceCreateInfo fence = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		if (v.CreateSemaphore(device, &exportable, NULL, &slot->released) != VK_SUCCESS ||
			v.CreateSemaphore(device, &plain, NULL, &slot->acquired) != VK_SUCCESS ||
			v.CreateCommandPool(device, &pool, NULL, &slot->acquirePool) != VK_SUCCESS ||
			v.CreateFence(device, &fence, NULL, &slot->acquireFence) != VK_SUCCESS) return;
		VkCommandBufferAllocateInfo command = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = slot->acquirePool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
		if (v.AllocateCommandBuffers(device, &command, &slot->acquireCommand) != VK_SUCCESS) return;
	}
	v.gpuHandover = true;
}

bool hwVulkanStart(const struct retro_game_geometry* geometry) {
	if (!v.asked) return true;
	v.library = SDL_LoadObject("libvulkan.so.1");
	if (!v.library) v.library = SDL_LoadObject("libvulkan.so");
	if (!v.library) goto fail;
	v.get = (PFN_vkGetInstanceProcAddr) SDL_LoadFunction(v.library, "vkGetInstanceProcAddr");
	if (!v.get) goto fail;
	VkApplicationInfo fallback = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = APP_NAME, .apiVersion = VK_API_VERSION_1_1 };
	const VkApplicationInfo* appInfo = v.negotiation.get_application_info ? v.negotiation.get_application_info() : &fallback;
	if (v.negotiation.create_instance) {
		v.interface.instance = v.negotiation.create_instance(v.get, appInfo, createInstance, NULL);
	} else {
		VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = appInfo };
		v.interface.instance = createInstance(NULL, &info);
	}
	if (!v.interface.instance) goto fail;
#define LOAD(name) v.name = (PFN_vk##name) v.get(v.interface.instance, "vk" #name); if (!v.name) goto fail;
	INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
	struct retro_vulkan_context core = { 0 };
	if (v.negotiation.create_device2) {
		v.negotiated = v.negotiation.create_device2(&core, v.interface.instance, VK_NULL_HANDLE, VK_NULL_HANDLE, v.get, createDevice, NULL);
	}
	if (!v.negotiated && !defaultDevice(&core)) goto fail;
	v.interface.device = core.device; v.interface.gpu = core.gpu; v.interface.queue_index = core.queue_family_index;
#define LOAD(name) v.name = (PFN_vk##name) v.GetDeviceProcAddr(core.device, "vk" #name); if (!v.name) goto fail;
	DEVICE_FUNCTIONS(LOAD)
#undef LOAD
	v.interface.queue = core.queue;
	if (!v.interface.queue) v.GetDeviceQueue(core.device, core.queue_family_index, 0, &v.interface.queue);
	v.mutex = SDL_CreateMutex();
	if (!v.mutex) goto fail;
	for (unsigned i = 0; i < DOWNLOADS; i++) {
		struct Download* slot = &v.downloads[i];
		VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = core.queue_family_index,
			.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT };
		if (v.CreateCommandPool(core.device, &pool, NULL, &slot->pool) != VK_SUCCESS) goto fail;
		VkCommandBufferAllocateInfo commands = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = slot->pool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
		if (v.AllocateCommandBuffers(core.device, &commands, &slot->command) != VK_SUCCESS) goto fail;
		VkFenceCreateInfo fence = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		if (v.CreateFence(core.device, &fence, NULL, &slot->fence) != VK_SUCCESS) goto fail;
	}
	v.lastSubmitted = UINT32_MAX;
	setupHandover(core.device, core.queue_family_index);
	v.sharing = (struct VkglSharing) { &v, sharedImage };
	if (v.sharingDevice == core.device) hwSharedStart();
	v.interface.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
	v.interface.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
	v.interface.handle = &v;
	v.interface.get_device_proc_addr = v.GetDeviceProcAddr; v.interface.get_instance_proc_addr = v.get;
	v.interface.set_image = setImage; v.interface.get_sync_index = syncIndex; v.interface.get_sync_index_mask = syncMask;
	v.interface.wait_sync_index = waitSync; v.interface.lock_queue = lockQueue; v.interface.unlock_queue = unlockQueue;
	v.maxWidth = geometry->max_width; v.maxHeight = geometry->max_height;
	VkPhysicalDeviceProperties properties;
	v.GetPhysicalDeviceProperties(core.gpu, &properties);
	SDL_Log("%s: Vulkan frontend on %s", APP_NAME, properties.deviceName);
	v.reset = true;
	if (v.callback.context_reset) v.callback.context_reset();
	return true;
fail:
	osd("Can't initialize Vulkan; check the device's Vulkan driver");
	hwVulkanStop();
	return false;
}

bool hwVulkanResize(const struct retro_game_geometry* geometry) {
	if (!v.interface.device) return true;
	VkPhysicalDeviceProperties properties;
	v.GetPhysicalDeviceProperties(v.interface.gpu, &properties);
	if (!geometry->max_width || !geometry->max_height || geometry->max_width > properties.limits.maxImageDimension2D ||
					geometry->max_height > properties.limits.maxImageDimension2D) return false;
	v.maxWidth = geometry->max_width; v.maxHeight = geometry->max_height;
	return true;
}

static bool sizeBuffer(struct Download* slot, size_t size) {
	if (size <= slot->capacity) return true;
	dropBuffer(slot);
	VkDevice device = v.interface.device;
	VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
		.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
	if (v.CreateBuffer(device, &info, NULL, &slot->buffer) != VK_SUCCESS) return false;
	VkMemoryRequirements requirements;
	v.GetBufferMemoryRequirements(device, slot->buffer, &requirements);
	VkPhysicalDeviceMemoryProperties memory;
	v.GetPhysicalDeviceMemoryProperties(v.interface.gpu, &memory);
	uint32_t type = UINT32_MAX;
	int best = -1;
	for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
		VkMemoryPropertyFlags flags = memory.memoryTypes[i].propertyFlags;
		if ((requirements.memoryTypeBits & (1u << i)) && (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
			// Downloads are read by the CPU. Coherent but uncached memory can make
			// even a native-resolution frame take tens of milliseconds to convert.
			int score = ((flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? 2 : 0) |
				((flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ? 1 : 0);
			if (score > best) { type = i; best = score; }
		}
	}
	if (type == UINT32_MAX) return false;
	slot->cached = (memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
	slot->coherent = (memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	VkMemoryAllocateInfo allocation = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size, .memoryTypeIndex = type };
	if (v.AllocateMemory(device, &allocation, NULL, &slot->memory) != VK_SUCCESS ||
					v.BindBufferMemory(device, slot->buffer, slot->memory, 0) != VK_SUCCESS ||
					v.MapMemory(device, slot->memory, 0, VK_WHOLE_SIZE, 0, &slot->mapped) != VK_SUCCESS) return false;
	slot->capacity = size;
	SDL_Log("%s: Vulkan readback memory: %s, %s", APP_NAME,
		(memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? "CPU cached" : "uncached",
		slot->coherent ? "coherent" : "invalidated before reading");
	return true;
}

static const void* copyDownload(struct Download* slot) {
	if (!waitDownload(slot)) return NULL;
	VkDevice device = v.interface.device;
	size_t size = (size_t) slot->width * slot->height * 4;
	if (size > v.pixelCapacity) {
		uint32_t* pixels = realloc(v.pixels, size);
		if (!pixels) return NULL;
		v.pixels = pixels; v.pixelCapacity = size;
	}
	if (!slot->coherent) {
		VkMappedMemoryRange range = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = slot->memory, .size = VK_WHOLE_SIZE };
		if (v.InvalidateMappedMemoryRanges(device, 1, &range) != VK_SUCCESS) return NULL;
	}
	bool bgra = slot->format == VK_FORMAT_B8G8R8A8_UNORM || slot->format == VK_FORMAT_B8G8R8A8_SRGB;
	if (bgra && SDL_BYTEORDER == SDL_LIL_ENDIAN) memcpy(v.pixels, slot->mapped, size);
	else gpuPixelsToXrgb(v.pixels, slot->mapped, (size_t) slot->width * slot->height, bgra);
	return v.pixels;
}

const void* hwVulkanReadFrame(unsigned width, unsigned height, bool buffered) {
	if (!v.interface.device || !v.image || !width || !height || width > v.maxWidth || height > v.maxHeight) return NULL;
	if (!v.newImage && v.lastSubmitted < DOWNLOADS) {
		struct Download* previous = &v.downloads[v.lastSubmitted];
		return previous->valid && previous->width == width && previous->height == height ? copyDownload(previous) : NULL;
	}
	struct Download* slot = &v.downloads[v.index];
	if (!waitDownload(slot)) return NULL;
	unsigned previousIndex = v.lastSubmitted;
	VkFormat format = v.image->create_info.format;
	bool bgra = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
	if (!bgra && format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB) return NULL;
	if (v.sourceFamily != v.interface.queue_index && v.sourceFamily != VK_QUEUE_FAMILY_IGNORED) return NULL;
	if (!sizeBuffer(slot, (size_t) width * height * 4)) return NULL;
	slot->valid = false;
	VkDevice device = v.interface.device;
	if (v.ResetCommandPool(device, slot->pool, 0) != VK_SUCCESS || v.ResetFences(device, 1, &slot->fence) != VK_SUCCESS) return NULL;
	VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
	if (v.BeginCommandBuffer(slot->command, &begin) != VK_SUCCESS) return NULL;
	VkImageLayout layout = v.image->image_layout;
	// GENERAL images must stay in GENERAL; otherwise restore the layout promised by the core.
	VkImageLayout copyLayout = layout == VK_IMAGE_LAYOUT_GENERAL ? layout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	VkImageMemoryBarrier image = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = layout, .newLayout = copyLayout, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = v.image->create_info.image,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
	v.CmdPipelineBarrier(slot->command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &image);
	VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { width, height, 1 } };
	v.CmdCopyImageToBuffer(slot->command, image.image, copyLayout, slot->buffer, 1, &copy);
	image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; image.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	image.oldLayout = copyLayout; image.newLayout = layout;
	VkBufferMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = slot->buffer, .size = VK_WHOLE_SIZE };
	v.CmdPipelineBarrier(slot->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
		0, 0, NULL, 1, &host, 1, &image);
	if (v.EndCommandBuffer(slot->command) != VK_SUCCESS) return NULL;
	VkPipelineStageFlags* stages = v.waitCount ? malloc((size_t) v.waitCount * sizeof *stages) : NULL;
	if (v.waitCount && !stages) return NULL;
	for (uint32_t i = 0; i < v.waitCount; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = v.waitCount,
		.pWaitSemaphores = v.waits, .pWaitDstStageMask = stages, .commandBufferCount = 1, .pCommandBuffers = &slot->command };
	lockQueue(NULL);
	VkResult result = v.QueueSubmit(v.interface.queue, 1, &submit, slot->fence);
	unlockQueue(NULL);
	free(stages);
	if (result != VK_SUCCESS) return NULL;
	v.waitCount = 0;
	slot->width = width; slot->height = height; slot->format = format;
	slot->valid = slot->pending = true;
	v.lastSubmitted = v.index;
	v.index = (v.index + 1) % DOWNLOADS;
	v.newImage = false;
	// Large uncached downloads benefit from overlapping the preceding CPU copy
	// with the current GPU frame. Native-size frames and recording stay immediate.
	if (buffered && !slot->cached && (size_t) width * height * 4 >= (1u << 20) && previousIndex < DOWNLOADS) {
		struct Download* previous = &v.downloads[previousIndex];
		if (previous->valid && previous->width == width && previous->height == height) return copyDownload(previous);
	}
	return copyDownload(slot);
}

const void* hwVulkanRead(unsigned width, unsigned height) {
	return hwVulkanReadFrame(width, height, false);
}

bool hwVulkanCanPresent(void) {
	return v.interface.device && hwSharedReady() && v.image && v.imageIndex < DOWNLOADS &&
		v.shared[v.imageIndex].fd >= 0 && v.shared[v.imageIndex].id == (uint64_t) v.image->create_info.image;
}

void hwVulkanRendererReady(void) {
	if (v.interface.device && v.interface.device == v.sharingDevice && hwSharedStart()) v.sharing.image = sharedImage;
}

// The picture's queue ownership to GL (release) or back (acquire), recorded into command. After a
// GPU wait for GL (afterWait) the acquire's barrier takes in everything before it, so the core's
// later work on the queue comes after GL's copy.
static bool recordOwnership(VkCommandBuffer command, bool release, bool afterWait) {
	VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
	if (v.BeginCommandBuffer(command, &begin) != VK_SUCCESS) return false;
	VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask = release ? VK_ACCESS_MEMORY_WRITE_BIT : 0,
		.dstAccessMask = release ? 0 : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
		.oldLayout = release ? v.image->image_layout : VK_IMAGE_LAYOUT_GENERAL,
		.newLayout = release ? VK_IMAGE_LAYOUT_GENERAL : v.image->image_layout,
		.srcQueueFamilyIndex = release ? v.interface.queue_index : VK_QUEUE_FAMILY_FOREIGN_EXT,
		.dstQueueFamilyIndex = release ? VK_QUEUE_FAMILY_FOREIGN_EXT : v.interface.queue_index,
		.image = v.image->create_info.image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
	v.CmdPipelineBarrier(command, release || afterWait ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		release ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
	return v.EndCommandBuffer(command) == VK_SUCCESS;
}

// The release waits for the GPU on the CPU, unless it signals signal (the GPU hand-over), when it
// returns at once.
static bool sharedOwnership(struct Download* slot, bool release, VkSemaphore signal) {
	if (!waitDownload(slot)) return false;
	VkDevice device = v.interface.device;
	if (v.ResetCommandPool(device, slot->pool, 0) != VK_SUCCESS || v.ResetFences(device, 1, &slot->fence) != VK_SUCCESS) return false;
	if (!recordOwnership(slot->command, release, false)) return false;
	VkPipelineStageFlags* stages = v.waitCount ? malloc((size_t) v.waitCount * sizeof *stages) : NULL;
	if (v.waitCount && !stages) return false;
	for (unsigned i = 0; i < v.waitCount; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = v.waitCount,
		.pWaitSemaphores = v.waits, .pWaitDstStageMask = stages, .commandBufferCount = 1, .pCommandBuffers = &slot->command,
		.signalSemaphoreCount = signal ? 1 : 0, .pSignalSemaphores = &signal };
	lockQueue(NULL);
	VkResult result = v.QueueSubmit(v.interface.queue, 1, &submit, slot->fence);
	unlockQueue(NULL);
	free(stages);
	if (result != VK_SUCCESS) return false;
	slot->pending = true; v.waitCount = 0;
	return !release || signal || waitDownload(slot);
}

// A sync file waited for on the CPU, where Vulkan can't take it.
static void waitFile(int fd) {
	if (fd < 0) return;
	struct pollfd p = { fd, POLLIN, 0 };
	poll(&p, 1, -1);
	close(fd);
}

// The picture back from GL, its queue waiting for done (GL's copy, a sync file; -1 when GL finished it
// on the CPU), in the acquire's own command buffer so the release needn't have finished.
static bool sharedAcquireAfter(struct Download* slot, int done) {
	VkDevice device = v.interface.device;
	if (slot->acquirePending) {
		if (v.WaitForFences(device, 1, &slot->acquireFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
			waitFile(done);
			return false;
		}
		slot->acquirePending = false;
	}
	bool waiting = false;
	if (done >= 0) {
		VkImportSemaphoreFdInfoKHR import = { .sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, .semaphore = slot->acquired,
			.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, .fd = done };
		waiting = v.ImportSemaphoreFdKHR(device, &import) == VK_SUCCESS;
		if (!waiting) waitFile(done);
	}
	if (v.ResetCommandPool(device, slot->acquirePool, 0) != VK_SUCCESS || v.ResetFences(device, 1, &slot->acquireFence) != VK_SUCCESS ||
		!recordOwnership(slot->acquireCommand, false, waiting)) return false;
	VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = waiting ? 1 : 0,
		.pWaitSemaphores = &slot->acquired, .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &slot->acquireCommand };
	lockQueue(NULL);
	VkResult result = v.QueueSubmit(v.interface.queue, 1, &submit, slot->acquireFence);
	unlockQueue(NULL);
	if (result != VK_SUCCESS) return false;
	slot->acquirePending = true;
	return true;
}

bool hwVulkanPresent(SDL_Texture* texture, unsigned width, unsigned height) {
	if (!hwVulkanCanPresent()) return false;
	const struct HwSharedImage* image = &v.shared[v.imageIndex];
	if (image->width != width || image->height != height) return false;
	struct Download* slot = &v.downloads[v.imageIndex];
	bool shown;
	if (v.gpuHandover && hwSharedFences()) {
		// No waits on the CPU: Vulkan's picture goes to GL with a sync file, GL's copy back with another.
		if (!sharedOwnership(slot, true, slot->released)) return false;
		int ready = -1;
		VkSemaphoreGetFdInfoKHR get = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, .semaphore = slot->released,
			.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT };
		if (v.GetSemaphoreFdKHR(v.interface.device, &get, &ready) != VK_SUCCESS) {
			// (released stays signaled, so the hand-over stops here)
			v.gpuHandover = false;
			ready = -1;
			if (!waitDownload(slot)) return false;
		}
		int done = -1;
		shown = hwSharedPresentFenced(texture, v.imageIndex, image, ready, &done);
		if (!sharedAcquireAfter(slot, done)) return false;
		if (!v.handoverLogged) { SDL_Log("%s: Vulkan hand-over to GL on the GPU (sync files)", APP_NAME); v.handoverLogged = true; }
	} else {
		if (!sharedOwnership(slot, true, VK_NULL_HANDLE)) return false;
		shown = hwSharedPresent(texture, v.imageIndex, image);
		if (!sharedOwnership(slot, false, VK_NULL_HANDLE)) return false;
	}
	if (!shown) {
		SDL_Log("%s: Vulkan image import unavailable; using CPU presentation", APP_NAME);
		v.sharing.image = NULL;
		hwSharedStop();
		return false;
	}
	if (v.newImage) {
		v.lastSubmitted = UINT32_MAX;
		v.index = (v.index + 1) % DOWNLOADS;
		v.newImage = false;
	}
	if (!v.sharingLogged) { SDL_Log("%s: Vulkan GPU image sharing active", APP_NAME); v.sharingLogged = true; }
	return true;
}

#else
bool hwVulkanAsk(struct retro_hw_render_callback* callback) { return false; }
bool hwVulkanEnvironment(unsigned command, void* data) { return false; }
bool hwVulkanRunning(void) { return false; }
bool hwVulkanStart(const struct retro_game_geometry* geometry) { return true; }
bool hwVulkanResize(const struct retro_game_geometry* geometry) { return true; }
void hwVulkanStop(void) {}
const void* hwVulkanRead(unsigned width, unsigned height) { return NULL; }
const void* hwVulkanReadFrame(unsigned width, unsigned height, bool buffered) { return NULL; }
bool hwVulkanCanPresent(void) { return false; }
bool hwVulkanPresent(SDL_Texture* texture, unsigned width, unsigned height) { return false; }
void hwVulkanRendererReady(void) {}
#endif
