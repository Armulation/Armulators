/* Copyright (c) 2026 Magnominus
	* SPDX-License-Identifier: GPL-2.0-or-later */

// Vulkan cores render on a device owned by the frontend. Read their images back to the same
// XRGB8888 presentation path as GL, so SDL's menus, screenshots and recording keep working.
// A frame is finished before video_refresh returns: one sync slot, no swapchain or window surface.
#include "frontend.h"

#ifdef ARMULATORS_APP_VULKAN
#define VK_NO_PROTOTYPES
#include "libretro_vulkan.h"
#include <stdlib.h>
#include <string.h>
#include "pixels.h"

#define INSTANCE_FUNCTIONS(X) \
	X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) \
	X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceMemoryProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
	X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) X(CreateCommandPool) X(DestroyCommandPool) \
	X(AllocateCommandBuffers) X(ResetCommandPool) X(BeginCommandBuffer) X(EndCommandBuffer) \
	X(CreateFence) X(DestroyFence) X(ResetFences) X(WaitForFences) X(QueueSubmit) \
	X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) \
	X(BindBufferMemory) X(MapMemory) X(UnmapMemory) X(InvalidateMappedMemoryRanges) \
	X(CmdPipelineBarrier) X(CmdCopyImageToBuffer)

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
	bool asked, reset, negotiated, coherent;
	SDL_mutex* mutex;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	VkBuffer buffer;
	VkDeviceMemory memory;
	void* mapped;
	size_t capacity;
	uint32_t* pixels;
	const struct retro_vulkan_image* image;
	VkSemaphore* waits;
	uint32_t waitCount, sourceFamily;
	unsigned maxWidth, maxHeight;
} v;

static void lockQueue(void* handle) { SDL_LockMutex(v.mutex); }
static void unlockQueue(void* handle) { SDL_UnlockMutex(v.mutex); }
static uint32_t syncIndex(void* handle) { return 0; }
static uint32_t syncMask(void* handle) { return 1; }
// Readback is synchronous; by the next frame this slot is already idle.
static void waitSync(void* handle) {}

static void setImage(void* handle, const struct retro_vulkan_image* image, uint32_t count,
																					const VkSemaphore* semaphores, uint32_t family) {
	v.image = NULL;
	v.waitCount = 0;
	free(v.waits); v.waits = NULL;
	if (count) {
		if (!semaphores || !(v.waits = malloc((size_t) count * sizeof *v.waits))) return;
		memcpy(v.waits, semaphores, (size_t) count * sizeof *v.waits);
	}
	v.image = image; v.waitCount = count; v.sourceFamily = family;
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

static void dropBuffer(void) {
	VkDevice device = v.interface.device;
	if (v.mapped) v.UnmapMemory(device, v.memory);
	if (v.buffer) v.DestroyBuffer(device, v.buffer, NULL);
	if (v.memory) v.FreeMemory(device, v.memory, NULL);
	v.mapped = NULL; v.buffer = VK_NULL_HANDLE; v.memory = VK_NULL_HANDLE; v.capacity = 0;
}

void hwVulkanStop(void) {
	if (v.interface.device) {
		// Stop the core's worker before destroying anything it can submit work to.
		if (v.reset && v.callback.context_destroy) v.callback.context_destroy();
		if (v.DeviceWaitIdle) v.DeviceWaitIdle(v.interface.device);
		dropBuffer();
		if (v.fence) v.DestroyFence(v.interface.device, v.fence, NULL);
		if (v.pool) v.DestroyCommandPool(v.interface.device, v.pool, NULL);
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
	if (v.CreateDevice(gpu, info, NULL, &device) != VK_SUCCESS) return VK_NULL_HANDLE;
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
	VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = core.queue_family_index,
		.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT };
	if (v.CreateCommandPool(core.device, &pool, NULL, &v.pool) != VK_SUCCESS) goto fail;
	VkCommandBufferAllocateInfo commands = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = v.pool,
		.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
	if (v.AllocateCommandBuffers(core.device, &commands, &v.command) != VK_SUCCESS) goto fail;
	VkFenceCreateInfo fence = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	if (v.CreateFence(core.device, &fence, NULL, &v.fence) != VK_SUCCESS) goto fail;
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

static bool sizeBuffer(size_t size) {
	if (size <= v.capacity) return true;
	dropBuffer();
	uint32_t* pixels = realloc(v.pixels, size);
	if (!pixels) return false;
	v.pixels = pixels;
	VkDevice device = v.interface.device;
	VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
		.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
	if (v.CreateBuffer(device, &info, NULL, &v.buffer) != VK_SUCCESS) return false;
	VkMemoryRequirements requirements;
	v.GetBufferMemoryRequirements(device, v.buffer, &requirements);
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
	v.coherent = (memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	VkMemoryAllocateInfo allocation = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size, .memoryTypeIndex = type };
	if (v.AllocateMemory(device, &allocation, NULL, &v.memory) != VK_SUCCESS ||
					v.BindBufferMemory(device, v.buffer, v.memory, 0) != VK_SUCCESS ||
					v.MapMemory(device, v.memory, 0, VK_WHOLE_SIZE, 0, &v.mapped) != VK_SUCCESS) return false;
	v.capacity = size;
	SDL_Log("%s: Vulkan readback memory: %s, %s", APP_NAME,
		(memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? "CPU cached" : "uncached",
		v.coherent ? "coherent" : "invalidated before reading");
	return true;
}

const void* hwVulkanRead(unsigned width, unsigned height) {
	if (!v.interface.device || !v.image || !width || !height || width > v.maxWidth || height > v.maxHeight) return NULL;
	VkFormat format = v.image->create_info.format;
	bool bgra = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
	if (!bgra && format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB) return NULL;
	if (v.sourceFamily != v.interface.queue_index && v.sourceFamily != VK_QUEUE_FAMILY_IGNORED) return NULL;
	if (!sizeBuffer((size_t) width * height * 4)) return NULL;
	VkDevice device = v.interface.device;
	if (v.ResetCommandPool(device, v.pool, 0) != VK_SUCCESS || v.ResetFences(device, 1, &v.fence) != VK_SUCCESS) return NULL;
	VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
	if (v.BeginCommandBuffer(v.command, &begin) != VK_SUCCESS) return NULL;
	VkImageLayout layout = v.image->image_layout;
	// GENERAL images must stay in GENERAL; otherwise restore the layout promised by the core.
	VkImageLayout copyLayout = layout == VK_IMAGE_LAYOUT_GENERAL ? layout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	VkImageMemoryBarrier image = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout = layout, .newLayout = copyLayout, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = v.image->create_info.image,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
	v.CmdPipelineBarrier(v.command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &image);
	VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { width, height, 1 } };
	v.CmdCopyImageToBuffer(v.command, image.image, copyLayout, v.buffer, 1, &copy);
	image.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; image.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	image.oldLayout = copyLayout; image.newLayout = layout;
	VkBufferMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = v.buffer, .size = VK_WHOLE_SIZE };
	v.CmdPipelineBarrier(v.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
		0, 0, NULL, 1, &host, 1, &image);
	if (v.EndCommandBuffer(v.command) != VK_SUCCESS) return NULL;
	VkPipelineStageFlags* stages = v.waitCount ? malloc((size_t) v.waitCount * sizeof *stages) : NULL;
	if (v.waitCount && !stages) return NULL;
	for (uint32_t i = 0; i < v.waitCount; i++) stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = v.waitCount,
		.pWaitSemaphores = v.waits, .pWaitDstStageMask = stages, .commandBufferCount = 1, .pCommandBuffers = &v.command };
	lockQueue(NULL);
	VkResult result = v.QueueSubmit(v.interface.queue, 1, &submit, v.fence);
	unlockQueue(NULL);
	free(stages);
	if (result != VK_SUCCESS) return NULL;
	v.waitCount = 0;
	if (v.WaitForFences(device, 1, &v.fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return NULL;
	if (!v.coherent) {
		VkMappedMemoryRange range = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = v.memory, .size = VK_WHOLE_SIZE };
		if (v.InvalidateMappedMemoryRanges(device, 1, &range) != VK_SUCCESS) return NULL;
	}
	gpuPixelsToXrgb(v.pixels, v.mapped, (size_t) width * height, bgra);
	return v.pixels;
}
#else
bool hwVulkanAsk(struct retro_hw_render_callback* callback) { return false; }
bool hwVulkanEnvironment(unsigned command, void* data) { return false; }
bool hwVulkanRunning(void) { return false; }
bool hwVulkanStart(const struct retro_game_geometry* geometry) { return true; }
bool hwVulkanResize(const struct retro_game_geometry* geometry) { return true; }
void hwVulkanStop(void) {}
const void* hwVulkanRead(unsigned width, unsigned height) { return NULL; }
#endif
