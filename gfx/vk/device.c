/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// The device: loading Vulkan, creating an instance and device (or using a libretro frontend's), finding
// out what the GPU can do, keeping pipelines between runs, and handing the picture to the frontend.

#include "vk.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void destroy(GfxDevice* device);
static const struct GfxBackend backend;

static bool fail(char* error, size_t size, const char* what) {
	if (error && size) {
		snprintf(error, size, "%s", what);
	}
	return false;
}

// ---- Loading Vulkan's functions

static bool loadLoader(struct VkDev* d, PFN_vkGetInstanceProcAddr get) {
#define LOAD(name) if (!(d->vk.name = (PFN_vk##name) get(NULL, "vk" #name))) return false;
#define LOAD_OPTIONAL(name) d->vk.name = (PFN_vk##name) get(NULL, "vk" #name);
	GFX_VK_LOADER(LOAD)
	GFX_VK_LOADER_OPTIONAL(LOAD_OPTIONAL)
#undef LOAD
#undef LOAD_OPTIONAL
	return true;
}

static bool loadInstance(struct VkDev* d, PFN_vkGetInstanceProcAddr get) {
#define LOAD(name) if (!(d->vk.name = (PFN_vk##name) get(d->instance, "vk" #name))) return false;
#define LOAD_OPTIONAL(name) d->vk.name = (PFN_vk##name) get(d->instance, "vk" #name);
	GFX_VK_INSTANCE(LOAD)
	GFX_VK_INSTANCE_OPTIONAL(LOAD_OPTIONAL)
#undef LOAD
#undef LOAD_OPTIONAL
	return true;
}

static bool loadDevice(struct VkDev* d) {
#define LOAD(name) if (!(d->vk.name = (PFN_vk##name) d->vk.GetDeviceProcAddr(d->device, "vk" #name))) return false;
#define LOAD_OPTIONAL(name) d->vk.name = (PFN_vk##name) d->vk.GetDeviceProcAddr(d->device, "vk" #name);
	GFX_VK_DEVICE(LOAD)
	GFX_VK_DEVICE_OPTIONAL(LOAD_OPTIONAL)
	GFX_VK_DYNAMIC_BLEND(LOAD_OPTIONAL)
	// Loaded by the core name where the device has Vulkan 1.3, otherwise by the EXT name.
#define LOAD_DYNAMIC(name)                                                                      \
	if (!(d->vk.name = (PFN_vk##name) d->vk.GetDeviceProcAddr(d->device, "vk" #name))) {       \
		d->vk.name = (PFN_vk##name) d->vk.GetDeviceProcAddr(d->device, "vk" #name "EXT");      \
	}
	GFX_VK_DYNAMIC(LOAD_DYNAMIC)
#undef LOAD_DYNAMIC
#undef LOAD
#undef LOAD_OPTIONAL
	if (!d->vk.CmdBeginRendering) {
		d->vk.CmdBeginRendering = (PFN_vkCmdBeginRendering) d->vk.GetDeviceProcAddr(d->device, "vkCmdBeginRenderingKHR");
		d->vk.CmdEndRendering = (PFN_vkCmdEndRendering) d->vk.GetDeviceProcAddr(d->device, "vkCmdEndRenderingKHR");
	}
	return true;
}

// ---- Choosing what a device is created with

// What a device on a GPU is created with: the queue family for graphics and compute (and for the
// surface, if there is one), and the extensions and features the GPU has that help gfx draw, chained
// for VkDeviceCreateInfo.
struct Choice {
	uint32_t family, presentFamily;
	const char* extensions[16];
	uint32_t extensionCount;
	VkPhysicalDeviceFeatures features;
	VkPhysicalDeviceFeatures2 features2;
	VkPhysicalDeviceDynamicRenderingFeatures dynamic;
	VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT order;
	VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR localRead;
	VkPhysicalDeviceExtendedDynamicStateFeaturesEXT state;
	VkPhysicalDeviceExtendedDynamicState2FeaturesEXT state2;
	VkPhysicalDeviceExtendedDynamicState3FeaturesEXT state3;
	VkPhysicalDevice8BitStorageFeatures bytes;
	VkPhysicalDevice16BitStorageFeatures halves;
	VkPhysicalDeviceShaderFloat16Int8Features arithmetic;
	VkPhysicalDeviceShaderAtomicInt64Features atomics;
	bool useFeatures2, pushDescriptors, memoryBudget, dynamicRendering, ordered, localReads;
	bool dynamicState, dynamicState2, dynamicBlend, dynamicCore, smallStorage, smallMath, atomics64;
	float priority;
	VkDeviceQueueCreateInfo queues[2];
	VkDeviceCreateInfo info;
};

static bool hasExtension(const VkExtensionProperties* list, uint32_t count, const char* name) {
	for (uint32_t i = 0; i < count; ++i) {
		if (!strcmp(list[i].extensionName, name)) {
			return true;
		}
	}
	return false;
}

// Gets a GPU's queue families, up to 16, asking for the count first.
static uint32_t queueFamilies(PFN_vkGetPhysicalDeviceQueueFamilyProperties families, VkPhysicalDevice gpu, VkQueueFamilyProperties f[16]) {
	uint32_t n = 0;
	families(gpu, &n, NULL);
	n = n < 16 ? n : 16;
	families(gpu, &n, f);
	return n;
}

// version is the instance's Vulkan version, or 0 if unknown. Dynamic rendering and dynamic state are core
// in 1.3, so they need the instance to be 1.3 too.
static bool choose(VkInstance instance, PFN_vkGetInstanceProcAddr get, VkPhysicalDevice gpu, VkSurfaceKHR surface,
                   uint32_t version, bool allowDynamic, bool allowPush, bool allowState, struct Choice* c) {
	PFN_vkGetPhysicalDeviceProperties properties = (PFN_vkGetPhysicalDeviceProperties) get(instance, "vkGetPhysicalDeviceProperties");
	PFN_vkGetPhysicalDeviceQueueFamilyProperties families =
	    (PFN_vkGetPhysicalDeviceQueueFamilyProperties) get(instance, "vkGetPhysicalDeviceQueueFamilyProperties");
	PFN_vkGetPhysicalDeviceSurfaceSupportKHR presents = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR) get(instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
	PFN_vkGetPhysicalDeviceFeatures features = (PFN_vkGetPhysicalDeviceFeatures) get(instance, "vkGetPhysicalDeviceFeatures");
	PFN_vkEnumerateDeviceExtensionProperties extensions = (PFN_vkEnumerateDeviceExtensionProperties) get(instance, "vkEnumerateDeviceExtensionProperties");
	if (!gpu || !properties || !families || !features || !extensions || (surface && !presents)) {
		return false;
	}
	memset(c, 0, sizeof *c);
	VkPhysicalDeviceProperties p;
	properties(gpu, &p);
	VkQueueFamilyProperties f[16];
	uint32_t const n = queueFamilies(families, gpu, f);
	// Use one family for graphics, compute and the surface if there is one, otherwise one for each.
	c->family = c->presentFamily = UINT32_MAX;
	for (uint32_t i = 0; i < n; ++i) {
		VkBool32 can = !surface;
		if (surface) {
			presents(gpu, i, surface, &can);
		}
		bool const draws = (f[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
		if (draws && can) {
			c->family = c->presentFamily = i;
			break;
		}
		c->family = draws && c->family == UINT32_MAX ? i : c->family;
		c->presentFamily = can && c->presentFamily == UINT32_MAX ? i : c->presentFamily;
	}
	if (c->family == UINT32_MAX || c->presentFamily == UINT32_MAX) {
		return false;
	}

	uint32_t count = 0;
	VkExtensionProperties* list = NULL;
	if (extensions(gpu, NULL, &count, NULL) == VK_SUCCESS && (list = calloc(count ? count : 1, sizeof *list))) {
		extensions(gpu, NULL, &count, list);
	}
	// A window needs the swapchain extension, which any GPU that presents to it has.
	if (surface) {
		if (!hasExtension(list, count, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
			free(list);
			return false;
		}
		c->extensions[c->extensionCount++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	}
	// Push descriptors need Vulkan 1.1 or properties2, which a frontend's instance may not have.
	if (allowPush && p.apiVersion >= VK_API_VERSION_1_1 && hasExtension(list, count, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) {
		c->extensions[c->extensionCount++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
		c->pushDescriptors = true;
	}
	// Lets the driver report how much memory is left, so VMA can stay within it.
	if (p.apiVersion >= VK_API_VERSION_1_1 && hasExtension(list, count, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
		c->extensions[c->extensionCount++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
		c->memoryBudget = true;
	}
	const char* order = hasExtension(list, count, VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME)
	                        ? VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME
	                    : hasExtension(list, count, VK_ARM_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME)
	                        ? VK_ARM_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME
	                        : NULL;
	// Extended dynamic state 1 and 2 are core in 1.3 (with nothing to enable), otherwise they come from
	// their extensions. The blend state from 3 only comes from its extension.
	bool const stateCore = allowState && p.apiVersion >= VK_API_VERSION_1_3 && version >= VK_API_VERSION_1_3;
	bool const stateExtension = allowState && !stateCore && hasExtension(list, count, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
	bool const state2Extension = allowState && !stateCore && hasExtension(list, count, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
	bool const state3Extension = allowState && hasExtension(list, count, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
	// With dynamic rendering, a draw reads the target it draws into through this and rasterization order.
	bool const localReadExtension = hasExtension(list, count, VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
	c->dynamicState = c->dynamicState2 = c->dynamicCore = stateCore;
	// Storage buffers accessed a byte or a halfword at a time (8- and 16-bit storage, core in 1.2 and
	// 1.1), enabled through their extensions, which drivers still list. 8-bit storage needs the storage
	// buffer storage class (core in 1.1).
	bool const small = p.apiVersion >= VK_API_VERSION_1_1 && hasExtension(list, count, VK_KHR_8BIT_STORAGE_EXTENSION_NAME) &&
	                   hasExtension(list, count, VK_KHR_16BIT_STORAGE_EXTENSION_NAME);
	bool const storageClass = hasExtension(list, count, VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME);
	// 16-bit floats and integers in shader arithmetic. float16 and int8 are core in 1.2 and enabled through
	// their extension, and int16 is in Vulkan 1.0. Adreno fits two of them in a register.
	bool const math = p.apiVersion >= VK_API_VERSION_1_1 && hasExtension(list, count, VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME);
	// Atomics on 64-bit integers in storage buffers, core in 1.2 and enabled through their extension.
	bool const atomics = p.apiVersion >= VK_API_VERSION_1_1 && hasExtension(list, count, VK_KHR_SHADER_ATOMIC_INT64_EXTENSION_NAME);
	free(list);

	VkPhysicalDeviceFeatures has;
	features(gpu, &has);
	c->features.fragmentStoresAndAtomics = has.fragmentStoresAndAtomics;
	c->features.vertexPipelineStoresAndAtomics = has.vertexPipelineStoresAndAtomics;
	c->features.independentBlend = has.independentBlend;
	c->features.sampleRateShading = has.sampleRateShading;
	c->features.shaderInt16 = has.shaderInt16;

	// Newer features are queried through features2, or on a Vulkan 1.0 GPU (some Adrenos) through the
	// properties2 extension's version of it.
	PFN_vkGetPhysicalDeviceFeatures2 features2 = (PFN_vkGetPhysicalDeviceFeatures2) get(
	    instance, p.apiVersion >= VK_API_VERSION_1_1 ? "vkGetPhysicalDeviceFeatures2" : "vkGetPhysicalDeviceFeatures2KHR");
	bool const wantDynamic = allowDynamic && p.apiVersion >= VK_API_VERSION_1_3 && version >= VK_API_VERSION_1_3;
	bool const wantLocalRead = wantDynamic && order && localReadExtension;
	if (features2 && (wantDynamic || order || stateExtension || state2Extension || state3Extension || small || math || atomics)) {
		// Ask what the GPU has, chaining only the structures its version or extensions know about.
		VkPhysicalDeviceDynamicRenderingFeatures dynamic = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, NULL, VK_FALSE };
		VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT ordered = {
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT, NULL, VK_FALSE, VK_FALSE, VK_FALSE
		};
		VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR reads = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR, NULL, VK_FALSE };
		VkPhysicalDeviceExtendedDynamicStateFeaturesEXT state = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, NULL, VK_FALSE };
		VkPhysicalDeviceExtendedDynamicState2FeaturesEXT state2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT };
		VkPhysicalDeviceExtendedDynamicState3FeaturesEXT state3 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT };
		VkPhysicalDevice8BitStorageFeatures bytes = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES };
		VkPhysicalDevice16BitStorageFeatures halves = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES };
		VkPhysicalDeviceShaderFloat16Int8Features arithmetic = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES };
		VkPhysicalDeviceShaderAtomicInt64Features wide = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES };
		void* query = NULL;
#define CHAIN(want, s)       \
	if (want) {              \
		(s).pNext = query;   \
		query = &(s);        \
	}
		CHAIN(wantDynamic, dynamic)
		CHAIN(order, ordered)
		CHAIN(wantLocalRead, reads)
		CHAIN(stateExtension, state)
		CHAIN(state2Extension, state2)
		CHAIN(state3Extension, state3)
		CHAIN(small, bytes)
		CHAIN(small, halves)
		CHAIN(math, arithmetic)
		CHAIN(atomics, wide)
#undef CHAIN
		VkPhysicalDeviceFeatures2 all = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, query, { 0 } };
		features2(gpu, &all);
		void* next = NULL;
		if (stateExtension && state.extendedDynamicState) {
			c->state = (VkPhysicalDeviceExtendedDynamicStateFeaturesEXT) { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, next, VK_TRUE };
			next = &c->state;
			c->extensions[c->extensionCount++] = VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME;
			c->dynamicState = true;
		}
		if (c->dynamicState && state2Extension && state2.extendedDynamicState2) {
			c->state2 = (VkPhysicalDeviceExtendedDynamicState2FeaturesEXT) { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, next,
				                                                             VK_TRUE, VK_FALSE, VK_FALSE };
			next = &c->state2;
			c->extensions[c->extensionCount++] = VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME;
			c->dynamicState2 = true;
		}
		if (c->dynamicState && state3Extension && state3.extendedDynamicState3ColorBlendEnable && state3.extendedDynamicState3ColorBlendEquation &&
		    state3.extendedDynamicState3ColorWriteMask) {
			c->state3 = (VkPhysicalDeviceExtendedDynamicState3FeaturesEXT) { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, .pNext = next };
			c->state3.extendedDynamicState3ColorBlendEnable = c->state3.extendedDynamicState3ColorBlendEquation =
			    c->state3.extendedDynamicState3ColorWriteMask = VK_TRUE;
			next = &c->state3;
			c->extensions[c->extensionCount++] = VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME;
			c->dynamicBlend = true;
		}
		if (wantDynamic && dynamic.dynamicRendering) {
			c->dynamic = (VkPhysicalDeviceDynamicRenderingFeatures) { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, next, VK_TRUE };
			next = &c->dynamic;
			c->dynamicRendering = true;
		}
		if (order && ordered.rasterizationOrderColorAttachmentAccess) {
			c->order = (VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT) {
				VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT, next, VK_TRUE, VK_FALSE, VK_FALSE
			};
			next = &c->order;
			c->extensions[c->extensionCount++] = order;
			c->ordered = true;
		}
		if (c->dynamicRendering && c->ordered && wantLocalRead && reads.dynamicRenderingLocalRead) {
			c->localRead = (VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR) {
				VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR, next, VK_TRUE
			};
			next = &c->localRead;
			c->extensions[c->extensionCount++] = VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME;
			c->localReads = true;
		}
		if (small && bytes.storageBuffer8BitAccess && halves.storageBuffer16BitAccess) {
			c->bytes = (VkPhysicalDevice8BitStorageFeatures) { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES, .pNext = next,
				                                               .storageBuffer8BitAccess = VK_TRUE };
			c->halves = (VkPhysicalDevice16BitStorageFeatures) { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES, .pNext = &c->bytes,
				                                                 .storageBuffer16BitAccess = VK_TRUE };
			next = &c->halves;
			c->extensions[c->extensionCount++] = VK_KHR_8BIT_STORAGE_EXTENSION_NAME;
			c->extensions[c->extensionCount++] = VK_KHR_16BIT_STORAGE_EXTENSION_NAME;
			if (storageClass) {
				c->extensions[c->extensionCount++] = VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME;
			}
			c->smallStorage = true;
		}
		if (math && arithmetic.shaderFloat16 && c->features.shaderInt16) {
			c->arithmetic = (VkPhysicalDeviceShaderFloat16Int8Features) { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES, .pNext = next,
				                                                          .shaderFloat16 = VK_TRUE, .shaderInt8 = arithmetic.shaderInt8 };
			next = &c->arithmetic;
			c->extensions[c->extensionCount++] = VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME;
			c->smallMath = true;
		}
		if (atomics && wide.shaderBufferInt64Atomics && has.shaderInt64) {
			c->atomics = (VkPhysicalDeviceShaderAtomicInt64Features) { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES, .pNext = next,
				                                                       .shaderBufferInt64Atomics = VK_TRUE };
			next = &c->atomics;
			c->extensions[c->extensionCount++] = VK_KHR_SHADER_ATOMIC_INT64_EXTENSION_NAME;
			c->features.shaderInt64 = VK_TRUE;
			c->atomics64 = true;
		}
		if (next) {
			c->features2 = (VkPhysicalDeviceFeatures2) { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, next, c->features };
			c->useFeatures2 = true;
		}
	}

	c->priority = 1.0f;
	c->queues[0] = (VkDeviceQueueCreateInfo) { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, c->family, 1, &c->priority };
	c->queues[1] = (VkDeviceQueueCreateInfo) { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, c->presentFamily, 1, &c->priority };
	c->info = (VkDeviceCreateInfo) { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, c->useFeatures2 ? &c->features2 : NULL, 0,
		                             c->presentFamily == c->family ? 1u : 2u, c->queues, 0, NULL, c->extensionCount, c->extensions,
		                             c->useFeatures2 ? NULL : &c->features };
	return true;
}

// Picks the GPU for a device: discrete first, then integrated, then any other, as long as it has a
// graphics and compute queue.
static VkPhysicalDevice bestGpu(VkInstance instance, PFN_vkGetInstanceProcAddr get) {
	PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices) get(instance, "vkEnumeratePhysicalDevices");
	PFN_vkGetPhysicalDeviceProperties properties = (PFN_vkGetPhysicalDeviceProperties) get(instance, "vkGetPhysicalDeviceProperties");
	PFN_vkGetPhysicalDeviceQueueFamilyProperties families =
	    (PFN_vkGetPhysicalDeviceQueueFamilyProperties) get(instance, "vkGetPhysicalDeviceQueueFamilyProperties");
	VkPhysicalDevice gpus[16];
	uint32_t count = 0;
	if (!enumerate || !properties || !families || enumerate(instance, &count, NULL) < 0) {
		return VK_NULL_HANDLE;
	}
	count = count < 16 ? count : 16;
	if (enumerate(instance, &count, gpus) < 0) {
		return VK_NULL_HANDLE;
	}
	static const int ranks[] = { [VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU] = 4, [VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU] = 3,
		                         [VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU] = 2, [VK_PHYSICAL_DEVICE_TYPE_CPU] = 1 };
	VkPhysicalDevice best = VK_NULL_HANDLE;
	int bestRank = -1;
	for (uint32_t i = 0; i < count; ++i) {
		VkPhysicalDeviceProperties p;
		properties(gpus[i], &p);
		VkQueueFamilyProperties f[16];
		uint32_t const n = queueFamilies(families, gpus[i], f);
		int const rank = p.deviceType <= VK_PHYSICAL_DEVICE_TYPE_CPU ? ranks[p.deviceType] : 0;
		for (uint32_t k = 0; k < n; ++k) {
			if ((f[k].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (f[k].queueFlags & VK_QUEUE_COMPUTE_BIT) && rank > bestRank) {
				best = gpus[i], bestRank = rank;
			}
		}
	}
	return best;
}

// Returns the Vulkan version gfx creates an instance for: the loader's, capped at 1.3. 1.2 is treated as
// 1.1, because gfx needs nothing that 1.2 made core.
static uint32_t instanceVersion(PFN_vkGetInstanceProcAddr get) {
	PFN_vkEnumerateInstanceVersion enumerate = (PFN_vkEnumerateInstanceVersion) get(NULL, "vkEnumerateInstanceVersion");
	uint32_t version = VK_API_VERSION_1_0;
	if (!enumerate || enumerate(&version) != VK_SUCCESS) {
		version = VK_API_VERSION_1_0;
	}
	return version >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : version >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
}

// ---- What the devices gfx created have

// Devices created from gfx's choice, and what they were created with. These are a libretro frontend's
// (through create_device2 in gfxVkNegotiation) and gfx's own (an app's, which cores in the same program
// look up here).
struct Made {
	VkDevice device;
	uint32_t version;  // the instance's Vulkan version, 0 if unknown
	bool pushDescriptors, ordered, fragmentStores, dynamicState, dynamicState2, dynamicBlend, dynamicCore, memoryBudget, dynamicRendering, localReads;
	bool smallStorage, smallMath, atomics64;
};
static struct Made made[8];
static int madeNext;
static pthread_mutex_t madeLock = PTHREAD_MUTEX_INITIALIZER;

static void remember(VkDevice device, uint32_t version, const struct Choice* c) {
	pthread_mutex_lock(&madeLock);
	// A destroyed device's handle can come back for a new one, so an older entry with it has to go.
	for (size_t i = 0; i < sizeof made / sizeof *made; ++i) {
		if (made[i].device == device) {
			made[i] = (struct Made) { 0 };
		}
	}
	made[madeNext] = (struct Made) { device, version, c->pushDescriptors, c->ordered, c->features.fragmentStoresAndAtomics,
		                             c->dynamicState, c->dynamicState2, c->dynamicBlend, c->dynamicCore, c->memoryBudget, c->dynamicRendering, c->localReads,
		                             c->smallStorage, c->smallMath, c->atomics64 };
	madeNext = (madeNext + 1) % (int) (sizeof made / sizeof *made);
	pthread_mutex_unlock(&madeLock);
}

// ---- Validation layer messages

static VKAPI_ATTR VkBool32 VKAPI_CALL message(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
	(void) types;
	struct VkDev* d = user;
	bool const error = severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	if (error) {
		__atomic_add_fetch(&d->validationErrors, 1, __ATOMIC_RELAXED);
	}
	// Newer layers leave the message ID (the VUID) out of the text.
	const char* id = data->pMessageIdName && !strstr(data->pMessage, data->pMessageIdName) ? data->pMessageIdName : NULL;
	gfxLog(&d->base, "Vulkan %s%s%s%s: %s", error ? "error" : "warning", id ? " [" : "", id ? id : "", id ? "]" : "", data->pMessage);
	return VK_FALSE;
}

// ---- gfx's own device

static bool ownDevice(struct VkDev* d, char* error, size_t errorSize) {
	static const char* const libraries[] = { "libvulkan.so.1", "libvulkan.so", "libvulkan.1.dylib" };
	for (size_t i = 0; i < sizeof libraries / sizeof *libraries && !d->library; ++i) {
		d->library = dlopen(libraries[i], RTLD_NOW | RTLD_LOCAL);
	}
	PFN_vkGetInstanceProcAddr get = d->library ? (PFN_vkGetInstanceProcAddr) dlsym(d->library, "vkGetInstanceProcAddr") : NULL;
	if (!get || !loadLoader(d, get)) {
		return fail(error, errorSize, "no Vulkan loader (libvulkan)");
	}
	d->getInstanceProcAddr = get;
	uint32_t const version = instanceVersion(get);
	d->apiVersion = version;

	uint32_t count = 0;
	VkExtensionProperties* available = NULL;
	if (d->vk.EnumerateInstanceExtensionProperties(NULL, &count, NULL) == VK_SUCCESS && (available = calloc(count ? count : 1, sizeof *available))) {
		d->vk.EnumerateInstanceExtensionProperties(NULL, &count, available);
	}
	const char* extensions[32];
	uint32_t extensionCount = 0;
	if (version < VK_API_VERSION_1_1 && hasExtension(available, count, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME)) {
		extensions[extensionCount++] = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
	}
	bool messages = false;
	const char* layer = "VK_LAYER_KHRONOS_validation";
	bool layerFound = false;
	if (d->options.validation) {
		uint32_t layers = 0;
		VkLayerProperties* list = NULL;
		if (d->vk.EnumerateInstanceLayerProperties(&layers, NULL) == VK_SUCCESS && (list = calloc(layers ? layers : 1, sizeof *list))) {
			d->vk.EnumerateInstanceLayerProperties(&layers, list);
			for (uint32_t i = 0; i < layers; ++i) {
				layerFound |= !strcmp(list[i].layerName, layer);
			}
		}
		free(list);
		if (!layerFound) {
			gfxLog(&d->base, "the Vulkan validation layer (%s) isn't installed", layer);
		}
		messages = layerFound && hasExtension(available, count, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
		if (messages) {
			extensions[extensionCount++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
		}
	}
	for (int i = 0; i < d->options.instanceExtensionCount && extensionCount < 32; ++i) {
		if (!hasExtension(available, count, d->options.instanceExtensions[i])) {
			free(available);
			snprintf(error, errorSize, "Vulkan instance extension %s missing", d->options.instanceExtensions[i]);
			return false;
		}
		extensions[extensionCount++] = d->options.instanceExtensions[i];
	}
	free(available);

	const char* name = d->options.application ? d->options.application : "Arqulators";
	VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, name, 1, "Arqulators gfx", 1, version };
	VkInstanceCreateInfo info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, layerFound ? 1u : 0u, layerFound ? &layer : NULL,
		                          extensionCount, extensions };
	if (d->vk.CreateInstance(&info, NULL, &d->instance) != VK_SUCCESS || !loadInstance(d, get)) {
		return fail(error, errorSize, "no Vulkan instance");
	}
	if (messages && d->vk.CreateDebugUtilsMessengerEXT) {
		// Include performance warnings, since most of what the layer's best practices checks find
		// (VK_LAYER_ENABLES) are those.
		VkDebugUtilsMessengerCreateInfoEXT m = {
			VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, NULL, 0,
			VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
			VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
			message, d
		};
		d->vk.CreateDebugUtilsMessengerEXT(d->instance, &m, NULL, &d->messenger);
	}

	if (d->options.surface && !(d->surface = d->options.surface(d->instance, d->options.user))) {
		return fail(error, errorSize, "no Vulkan surface for the window");
	}
	d->gpu = bestGpu(d->instance, get);
	struct Choice c;
	if (!choose(d->instance, get, d->gpu, d->surface, version, !d->options.noDynamicRendering, !d->options.noPushDescriptors,
	            !d->options.noDynamicState, &c)) {
		return fail(error, errorSize, "no Vulkan GPU with a graphics and compute queue");
	}
	if (d->vk.CreateDevice(d->gpu, &c.info, NULL, &d->device) != VK_SUCCESS) {
		return fail(error, errorSize, "no Vulkan device");
	}
	d->family = c.family, d->presentFamily = c.presentFamily;
	remember(d->device, version, &c);
	d->pushDescriptors = c.pushDescriptors;
	d->memoryBudget = c.memoryBudget;
	d->dynamicState = c.dynamicState, d->dynamicState2 = c.dynamicState2, d->dynamicBlend = c.dynamicBlend, d->dynamicCore = c.dynamicCore;
	d->dynamicRendering = c.dynamicRendering;
	d->localRead = c.localReads;
	d->base.caps.rasterizationOrder = c.ordered;
	d->base.caps.fragmentStores = c.features.fragmentStoresAndAtomics;
	d->base.caps.smallStorage = c.smallStorage;
	d->base.caps.smallMath = c.smallMath;
	d->base.caps.atomics64 = c.atomics64;
	d->own = true;
	return true;
}

GfxDevice* gfxVkCreate(const struct GfxVkOptions* options, char* error, size_t errorSize) {
	struct VkDev* d = calloc(1, sizeof *d);
	if (!d) {
		fail(error, errorSize, "out of memory");
		return NULL;
	}
	if (options) {
		d->options = *options;
	}
	d->base.backend = &backend;
	d->base.log = d->options.log, d->base.user = d->options.user;
	pthread_mutex_init(&d->queueLock, NULL);
	if (!ownDevice(d, error, errorSize) || !gvkCommon(d, error, errorSize)) {
		destroy(&d->base);
		return NULL;
	}
	return &d->base;
}

// ---- A libretro frontend's device

static const VkApplicationInfo* negotiationApplicationInfo;

static const VkApplicationInfo* negotiationApplication(void) {
	return negotiationApplicationInfo;
}

// Frontend instances created through the negotiation's create_instance, and the Vulkan version each one
// was created for.
static struct {
	VkInstance instance;
	uint32_t version;
} negotiated[4];
static int negotiatedNext;

// Creates the frontend's instance (negotiation version 2) for the newest Vulkan the loader has, up to
// 1.3, plus whatever the frontend adds through its wrapper. The core's devices on it then get what 1.3
// made core, including dynamic rendering. The core's application info sets the lowest version.
static VkInstance negotiationInstance(PFN_vkGetInstanceProcAddr get, const VkApplicationInfo* app, retro_vulkan_create_instance_wrapper_t create,
                                      void* opaque) {
	VkApplicationInfo info = app ? *app : (VkApplicationInfo) { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, NULL, 0, NULL, 0, VK_API_VERSION_1_0 };
	uint32_t version = instanceVersion(get);
	version = version > info.apiVersion ? version : info.apiVersion;
	info.apiVersion = version;
	VkInstanceCreateInfo const create_info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &info, 0, NULL, 0, NULL };
	VkInstance const instance = create(opaque, &create_info);
	if (instance) {
		pthread_mutex_lock(&madeLock);
		negotiated[negotiatedNext].instance = instance, negotiated[negotiatedNext].version = version;
		negotiatedNext = (negotiatedNext + 1) % (int) (sizeof negotiated / sizeof *negotiated);
		pthread_mutex_unlock(&madeLock);
	}
	return instance;
}

static bool negotiationDevice(struct retro_vulkan_context* context, VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface,
                              PFN_vkGetInstanceProcAddr get, retro_vulkan_create_device_wrapper_t create, void* opaque) {
	gpu = gpu ? gpu : bestGpu(instance, get);
	// The instance's Vulkan version if gfx created it. Otherwise it isn't known: a frontend's own
	// instance may be 1.0, so only Vulkan 1.0 devices are asked for on it.
	uint32_t version = 0;
	pthread_mutex_lock(&madeLock);
	for (size_t i = 0; i < sizeof negotiated / sizeof *negotiated; ++i) {
		if (negotiated[i].instance == instance) {
			version = negotiated[i].version;
		}
	}
	pthread_mutex_unlock(&madeLock);
	struct Choice c;
	if (!choose(instance, get, gpu, surface, version, true, true, true, &c)) {
		return false;
	}
	VkDevice const device = create(gpu, opaque, &c.info);
	PFN_vkGetDeviceProcAddr deviceProc = (PFN_vkGetDeviceProcAddr) get(instance, "vkGetDeviceProcAddr");
	PFN_vkGetDeviceQueue getQueue = device && deviceProc ? (PFN_vkGetDeviceQueue) deviceProc(device, "vkGetDeviceQueue") : NULL;
	if (!getQueue) {
		return false;
	}
	*context = (struct retro_vulkan_context) { gpu, device, VK_NULL_HANDLE, c.family, VK_NULL_HANDLE, c.presentFamily };
	getQueue(device, c.family, 0, &context->queue);
	getQueue(device, c.presentFamily, 0, &context->presentation_queue);
	remember(device, version, &c);
	return true;
}

const struct retro_hw_render_context_negotiation_interface_vulkan* gfxVkNegotiation(const VkApplicationInfo* application) {
	static const struct retro_hw_render_context_negotiation_interface_vulkan negotiation = {
		.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN,
		.interface_version = 2,
		.get_application_info = negotiationApplication,
		.create_instance = negotiationInstance,
		.create_device2 = negotiationDevice,
	};
	negotiationApplicationInfo = application;
	return &negotiation;
}

GfxDevice* gfxVkCreateLibretro(const struct retro_hw_render_interface_vulkan* frontend, const struct GfxVkOptions* options,
                               char* error, size_t errorSize) {
	if (!frontend || frontend->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN ||
	    frontend->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION) {
		fail(error, errorSize, "the frontend's Vulkan interface is missing or of another version");
		return NULL;
	}
	struct VkDev* d = calloc(1, sizeof *d);
	if (!d) {
		fail(error, errorSize, "out of memory");
		return NULL;
	}
	if (options) {
		d->options = *options;
	}
	d->base.backend = &backend;
	d->base.log = d->options.log, d->base.user = d->options.user;
	pthread_mutex_init(&d->queueLock, NULL);
	d->frontend = frontend;
	d->instance = frontend->instance, d->gpu = frontend->gpu, d->device = frontend->device, d->queue = frontend->queue;
	d->family = frontend->queue_index;
	if (!loadInstance(d, frontend->get_instance_proc_addr)) {
		free(d);
		fail(error, errorSize, "Vulkan functions missing");
		return NULL;
	}
	d->vk.GetDeviceProcAddr = frontend->get_device_proc_addr;
	d->getInstanceProcAddr = frontend->get_instance_proc_addr;
	d->apiVersion = VK_API_VERSION_1_0;
	// What the device has beyond core Vulkan: what gfx asked for if the device was created through gfx's
	// negotiation, otherwise nothing.
	pthread_mutex_lock(&madeLock);
	for (size_t i = 0; i < sizeof made / sizeof *made; ++i) {
		if (made[i].device == d->device) {
			d->pushDescriptors = made[i].pushDescriptors && !d->options.noPushDescriptors;
			d->base.caps.rasterizationOrder = made[i].ordered;
			d->base.caps.fragmentStores = made[i].fragmentStores;
			bool const state = !d->options.noDynamicState;
			d->dynamicState = made[i].dynamicState && state, d->dynamicState2 = made[i].dynamicState2 && state;
			d->dynamicBlend = made[i].dynamicBlend && state, d->dynamicCore = made[i].dynamicCore;
			// The instance's Vulkan version, if gfx created the instance too, for 1.3's dynamic
			// rendering and VMA's memory budget.
			d->apiVersion = made[i].version ? made[i].version : VK_API_VERSION_1_0;
			d->memoryBudget = made[i].memoryBudget;
			d->dynamicRendering = made[i].dynamicRendering && !d->options.noDynamicRendering;
			d->localRead = made[i].localReads;
			d->base.caps.smallStorage = made[i].smallStorage;
			d->base.caps.smallMath = made[i].smallMath;
			d->base.caps.atomics64 = made[i].atomics64;
		}
	}
	pthread_mutex_unlock(&madeLock);
	if (!gvkCommon(d, error, errorSize)) {
		destroy(&d->base);
		return NULL;
	}
	return &d->base;
}

// ---- Shared by both kinds of device

static void cachePath(struct VkDev* d, char* path, size_t size) {
	snprintf(path, size, "%s/gfx-vk-%08x-%08x.bin", d->cacheDirectory, d->properties.vendorID, d->properties.deviceID);
}

// Loads the pipelines made before on this GPU and driver, if the cache header says they belong to it.
static void cacheLoad(struct VkDev* d) {
	void* saved = NULL;
	size_t savedSize = 0;
	if (d->cacheDirectory[0]) {
		char path[1200];
		cachePath(d, path, sizeof path);
		FILE* in = fopen(path, "rb");
		long n = in && !fseek(in, 0, SEEK_END) ? ftell(in) : 0;
		saved = n >= 32 && n < (64 << 20) ? malloc((size_t) n) : NULL;
		if (saved && !fseek(in, 0, SEEK_SET) && fread(saved, 1, (size_t) n, in) == (size_t) n) {
			uint32_t header[4];
			memcpy(header, saved, sizeof header);
			bool const ours = header[0] >= 32 && header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && header[2] == d->properties.vendorID &&
			                  header[3] == d->properties.deviceID &&
			                  !memcmp((uint8_t*) saved + 16, d->properties.pipelineCacheUUID, VK_UUID_SIZE);
			savedSize = ours ? (size_t) n : 0;
		}
		if (in) {
			fclose(in);
		}
	}
	VkPipelineCacheCreateInfo info = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, NULL, 0, savedSize, savedSize ? saved : NULL };
	if (d->vk.CreatePipelineCache(d->device, &info, NULL, &d->cache) != VK_SUCCESS) {
		info.initialDataSize = 0, info.pInitialData = NULL;
		d->vk.CreatePipelineCache(d->device, &info, NULL, &d->cache);
	}
	free(saved);
}

static void cacheSave(struct VkDev* d) {
	size_t size = 0;
	if (!d->cacheDirectory[0] || !d->cache || d->vk.GetPipelineCacheData(d->device, d->cache, &size, NULL) != VK_SUCCESS || !size) {
		return;
	}
	void* data = malloc(size);
	if (data && d->vk.GetPipelineCacheData(d->device, d->cache, &size, data) == VK_SUCCESS) {
		char path[1200], temporary[1300];
		cachePath(d, path, sizeof path);
		snprintf(temporary, sizeof temporary, "%s.%ld.tmp", path, (long) getpid());
		FILE* out = fopen(temporary, "wb");
		if (out && fwrite(data, 1, size, out) == size && !fclose(out)) {
			rename(temporary, path);
		} else {
			if (out) {
				fclose(out);
			}
			remove(temporary);
		}
	}
	free(data);
}

// Writes the pipeline cache to disk while the device is alive, not only when it's destroyed, because a
// crash or a killed frontend would lose every pipeline made. It writes once pipelines have been made
// since the last write and none for a second (so a burst of compiles is over), and at most every ten
// seconds. It runs at the end of a turn on the drawing thread. The driver locks the cache while the
// worker thread makes pipelines in it.
void gvkCacheMaybeSave(struct VkDev* d) {
	int const made = __atomic_load_n(&d->pipelinesMade, __ATOMIC_RELAXED);
	if (!d->cacheDirectory[0] || made == d->cacheSavedMade) {
		return;
	}
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	double const now = (double) ts.tv_sec + (double) ts.tv_nsec * 1e-9;
	if (made != d->cacheSeenMade) {
		d->cacheSeenMade = made, d->cacheChangedTime = now;
		return;
	}
	if (now - d->cacheChangedTime < 1.0 || (d->cacheSavedTime > 0 && now - d->cacheSavedTime < 10.0)) {
		return;
	}
	cacheSave(d);
	d->cacheSavedMade = made, d->cacheSavedTime = now;
}

static int maxSamples(VkSampleCountFlags flags) {
	int most = 1;
	for (int s = 2; s <= 64; s *= 2) {
		most = (flags & (VkSampleCountFlags) s) ? s : most;
	}
	return most;
}

bool gvkCommon(struct VkDev* d, char* error, size_t errorSize) {
	if (!loadDevice(d)) {
		return fail(error, errorSize, "Vulkan device functions missing");
	}
	d->dynamicRendering = d->dynamicRendering && d->vk.CmdBeginRendering && d->vk.CmdEndRendering;
	d->localRead = d->localRead && d->dynamicRendering && d->base.caps.rasterizationOrder;
	d->pushDescriptors = d->pushDescriptors && d->vk.CmdPushDescriptorSetKHR;
	// Each feature also needs all of its functions, in case the driver left one out.
	d->dynamicState = d->dynamicState && d->vk.CmdSetCullMode && d->vk.CmdSetFrontFace && d->vk.CmdSetPrimitiveTopology &&
	                  d->vk.CmdSetDepthTestEnable && d->vk.CmdSetDepthWriteEnable && d->vk.CmdSetDepthCompareOp &&
	                  d->vk.CmdSetStencilTestEnable && d->vk.CmdSetStencilOp && d->vk.CmdBindVertexBuffers2;
	d->dynamicState2 = d->dynamicState && d->dynamicState2 && d->vk.CmdSetDepthBiasEnable;
	d->dynamicBlend = d->dynamicState && d->dynamicBlend && d->vk.CmdSetColorBlendEnableEXT && d->vk.CmdSetColorBlendEquationEXT &&
	                  d->vk.CmdSetColorWriteMaskEXT;
	if (!d->queue) {
		d->vk.GetDeviceQueue(d->device, d->family, 0, &d->queue);
	}
	if (d->surface) {
		d->vk.GetDeviceQueue(d->device, d->presentFamily, 0, &d->presentQueue);
	}
	if (d->options.cacheDirectory) {
		snprintf(d->cacheDirectory, sizeof d->cacheDirectory, "%s", d->options.cacheDirectory);
	}
	d->options.cacheDirectory = NULL, d->options.instanceExtensions = NULL, d->options.instanceExtensionCount = 0;
	d->vk.GetPhysicalDeviceProperties(d->gpu, &d->properties);
	d->vk.GetPhysicalDeviceMemoryProperties(d->gpu, &d->memory);
	d->apiVersion = d->properties.apiVersion < d->apiVersion ? VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(d->properties.apiVersion),
	                                                                              VK_API_VERSION_MINOR(d->properties.apiVersion), 0)
	                                                         : d->apiVersion;
	if (!gvkMemoryStart(d)) {
		return fail(error, errorSize, "no Vulkan memory allocator");
	}

	static const VkFormat formats[GFX_FORMATS] = {
		[GFX_FORMAT_RGBA8] = VK_FORMAT_R8G8B8A8_UNORM, [GFX_FORMAT_BGRA8] = VK_FORMAT_B8G8R8A8_UNORM,
		[GFX_FORMAT_RGB565] = VK_FORMAT_R5G6B5_UNORM_PACK16, [GFX_FORMAT_R8] = VK_FORMAT_R8_UNORM, [GFX_FORMAT_R16UI] = VK_FORMAT_R16_UINT,
		[GFX_FORMAT_R32UI] = VK_FORMAT_R32_UINT, [GFX_FORMAT_RG32UI] = VK_FORMAT_R32G32_UINT, [GFX_FORMAT_R32F] = VK_FORMAT_R32_SFLOAT, [GFX_FORMAT_RGBA16F] = VK_FORMAT_R16G16B16A16_SFLOAT,
		[GFX_FORMAT_DEPTH] = VK_FORMAT_D32_SFLOAT, [GFX_FORMAT_DEPTH_STENCIL] = VK_FORMAT_D24_UNORM_S8_UINT,
	};
	memcpy(d->formats, formats, sizeof formats);
	VkFormatProperties fp;
	d->vk.GetPhysicalDeviceFormatProperties(d->gpu, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
	if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
		d->formats[GFX_FORMAT_DEPTH_STENCIL] = VK_FORMAT_D32_SFLOAT_S8_UINT;
	}

	struct GfxCaps* caps = &d->base.caps;
	snprintf(caps->renderer, sizeof caps->renderer, "%.200s (Vulkan %u.%u)", d->properties.deviceName, VK_VERSION_MAJOR(d->properties.apiVersion),
	         VK_VERSION_MINOR(d->properties.apiVersion));
	caps->maxTextureSize = (int) d->properties.limits.maxImageDimension2D;
	caps->maxSamples = maxSamples(d->properties.limits.framebufferColorSampleCounts & d->properties.limits.framebufferDepthSampleCounts);
	caps->dynamicRendering = d->dynamicRendering;
	caps->pushDescriptors = d->pushDescriptors;
	caps->dynamicState = d->dynamicState;
	caps->dynamicBlend = d->dynamicBlend;
	// Framebuffer fetch uses local read with dynamic rendering, or input attachments with render passes.
	caps->framebufferFetch = d->base.caps.rasterizationOrder && (d->localRead || !d->dynamicRendering);
	// Timers need a queue whose timestamps have valid bits and a GPU that reports the timestamp period.
	VkQueueFamilyProperties families[16];
	uint32_t const familyCount = queueFamilies(d->vk.GetPhysicalDeviceQueueFamilyProperties, d->gpu, families);
	uint32_t const bits = d->family < familyCount ? families[d->family].timestampValidBits : 0;
	d->timestampMask = bits >= 64 ? UINT64_MAX : ((uint64_t) 1 << bits) - 1;
	caps->timers = caps->timersOverlap = bits && d->properties.limits.timestampPeriod > 0;

	cacheLoad(d);
	if (!gvkTurnsStart(d) || !gvkPipelinesStart(d)) {
		return fail(error, errorSize, "Vulkan resources unavailable");
	}
	d->dummyTexture = gvkTextureMake(d, &(struct GfxTextureInfo) { 1, 1, GFX_FORMAT_RGBA8, GFX_TEXTURE_SAMPLED | GFX_TEXTURE_STORAGE, 1 });
	d->dummyBuffer = calloc(1, sizeof *d->dummyBuffer);
	if (!d->dummyTexture || !d->dummyBuffer ||
	    !gvkBufferMake(d, d->dummyBuffer, 256,
	                   VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true)) {
		return fail(error, errorSize, "Vulkan resources unavailable");
	}
	memset(d->dummyBuffer->map, 0, 256);
	return true;
}

static void destroy(GfxDevice* device) {
	struct VkDev* d = DEV(device);
	if (d->device && d->vk.DestroyDevice) {
		if (d->turns[0].pool) {
			gvkFinish(device);
		}
		gvkSwapchainFree(d);
		if (d->dummyBuffer) {
			gvkBufferFree(d, d->dummyBuffer);
			free(d->dummyBuffer);
		}
		gvkPipelinesFree(d);
		gvkTurnsFree(d);
		// Free whatever the renderer left, including the pictures and the stand-ins.
		while (d->textures) {
			gvkTextureFree(d, d->textures);
		}
		while (d->buffers) {
			struct VkBuf* b = d->buffers;
			GVK_UNLINK(d->buffers, b);
			gvkBufferFree(d, b);
			free(b);
		}
		while (d->programList) {
			gvkProgramFree(d, d->programList);
		}
		while (d->timers) {
			gvkTimerFree(d, d->timers);
		}
		cacheSave(d);
		if (d->cache) {
			d->vk.DestroyPipelineCache(d->device, d->cache, NULL);
		}
		gvkMemoryFree(d);
		if (d->own) {
			d->vk.DestroyDevice(d->device, NULL);
		}
	}
	if (d->own && d->instance) {
		if (d->surface && d->vk.DestroySurfaceKHR) {
			d->vk.DestroySurfaceKHR(d->instance, d->surface, NULL);
		}
		if (d->messenger && d->vk.DestroyDebugUtilsMessengerEXT) {
			d->vk.DestroyDebugUtilsMessengerEXT(d->instance, d->messenger, NULL);
		}
		d->vk.DestroyInstance(d->instance, NULL);
	}
	if (d->library) {
		dlclose(d->library);
	}
	gvkCoreFree(d);
	pthread_mutex_destroy(&d->queueLock);
	free(d);
}

// ---- The picture

GfxTexture* gfxVkPicture(GfxDevice* device, int width, int height, enum GfxFormat format) {
	struct VkDev* d = DEV(device);
	int index = 0;
	if (d->frontend) {
		uint32_t const mask = d->frontend->get_sync_index_mask(d->frontend->handle);
		int const count = __builtin_popcount(mask) < 1 ? 1 : __builtin_popcount(mask) > PICTURES ? PICTURES : __builtin_popcount(mask);
		index = (int) (d->frontend->get_sync_index(d->frontend->handle) % (uint32_t) count);
		// The frontend may still be showing what it was last given in this slot.
		d->frontend->wait_sync_index(d->frontend->handle);
	}
	d->picture = index;
	struct VkTex* t = d->pictures[index].texture;
	if (!t || t->width != width || t->height != height || t->format != format) {
		if (t) {
			gvkDestroyTexture(device, (GfxTexture*) t);
		}
		d->pictures[index].texture = t = gvkTextureMake(d, &(struct GfxTextureInfo) { width, height, format, GFX_TEXTURE_SAMPLED | GFX_TEXTURE_TARGET, 1 });
	}
	return (GfxTexture*) t;
}

void gfxVkShow(GfxDevice* device, GfxTexture* picture) {
	struct VkDev* d = DEV(device);
	struct VkTex* t = TEX(picture);
	if (d->pass.open) {
		gvkEndPass(device);
	}
	// The frontend's commands follow these on the queue, so the second half of this barrier is for them.
	// The frontend samples the picture, so it goes in the sampled layout.
	struct VkUse const use = { t, gvkLayoutFor(t, USE_SAMPLED) };
	gvkBarrier(d, gvkMain(d), &use, 1, true);
	t->used = d->chunk;
	gvkFlush(device);
	if (d->frontend) {
		struct retro_vulkan_image* image = &d->pictures[d->picture].image;
		*image = (struct retro_vulkan_image) {
			t->view, t->layout,
			{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, t->image, VK_IMAGE_VIEW_TYPE_2D, t->vkFormat,
			  { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY },
			  { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } },
		};
		d->frontend->set_image(d->frontend->handle, image, 0, NULL, VK_QUEUE_FAMILY_IGNORED);
	}
}

VkDevice gfxVkDevice(GfxDevice* device) {
	return DEV(device)->device;
}

VkImage gfxVkImage(GfxTexture* texture) {
	return TEX(texture)->image;
}

VkImageView gfxVkImageView(GfxTexture* texture) {
	return TEX(texture)->view;
}

int gfxVkPipelines(GfxDevice* device) {
	return __atomic_load_n(&DEV(device)->pipelinesMade, __ATOMIC_RELAXED);
}

int gfxVkValidationErrors(GfxDevice* device) {
	return __atomic_load_n(&DEV(device)->validationErrors, __ATOMIC_RELAXED);
}

static const struct GfxBackend backend = {
	.Destroy = destroy,
	.MemoryUse = gvkMemoryUse,
	.CreateBuffer = gvkCreateBuffer,
	.DestroyBuffer = gvkDestroyBuffer,
	.MapBuffer = gvkMapBuffer,
	.UpdateBuffer = gvkUpdateBuffer,
	.Stream = gvkStream,
	.CopyBuffer = gvkCopyBuffer,
	.CreateTexture = gvkCreateTexture,
	.DestroyTexture = gvkDestroyTexture,
	.UploadTexture = gvkUploadTexture,
	.CopyTexture = gvkCopyTexture,
	.BlitTexture = gvkBlitTexture,
	.ResolveTexture = gvkResolveTexture,
	.ClearTexture = gvkClearTexture,
	.CreateProgram = gvkCreateProgram,
	.DestroyProgram = gvkDestroyProgram,
	.Prepare = gvkPrepare,
	.Prepared = gvkPrepared,
	.BeginPass = gvkBeginPass,
	.EndPass = gvkEndPass,
	.Viewport = gvkViewport,
	.Scissor = gvkScissor,
	.BlendColor = gvkBlendColor,
	.StencilReference = gvkStencilReference,
	.DepthBias = gvkDepthBias,
	.ClearRect = gvkClearRect,
	.Use = gvkUse,
	.Constants = gvkConstants,
	.BindBuffer = gvkBindBuffer,
	.BindTexture = gvkBindTexture,
	.BindStorageTexture = gvkBindStorageTexture,
	.BindVertices = gvkBindVertices,
	.BindIndices = gvkBindIndices,
	.Draw = gvkDraw,
	.DrawIndexed = gvkDrawIndexed,
	.Dispatch = gvkDispatch,
	.CreateReadback = gvkCreateReadback,
	.DestroyReadback = gvkDestroyReadback,
	.ReadTexture = gvkReadTexture,
	.ReadBuffer = gvkReadBuffer,
	.ReadbackWait = gvkReadbackWait,
	.CreateTimer = gvkCreateTimer,
	.DestroyTimer = gvkDestroyTimer,
	.TimerStart = gvkTimerStart,
	.TimerStop = gvkTimerStop,
	.TimerTake = gvkTimerTake,
	.Flush = gvkFlush,
	.Finish = gvkFinish,
};
