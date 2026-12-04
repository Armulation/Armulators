/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// gfx-alloc-bench times getting and giving back memory for images and buffers from 4 KB to 64 MB, four
// ways, to decide which way gfx should use:
//
//   own        a vkAllocateMemory of its own for each object
//   slab       vkgl's way: objects up to 256 KB get power-of-two pieces of 2 MB allocations, the rest
//              get their own
//   vma        AMD's Vulkan Memory Allocator, as gfx uses it (256 MB blocks on a large heap)
//   vma-32M    VMA with 32 MB blocks, which takes less memory up front but makes more allocations
//   vma-own    VMA with an allocation of its own for each object, to show VMA's own cost without pooling
//
// For each size it makes a batch and then destroys it, and reports each object's microseconds to make and
// to destroy. Then it churns like a texture cache does: half the objects are kept while the rest are
// destroyed and made again at random, and it reports the microseconds for each replacement. It also
// reports how many driver allocations each way made and how much memory it took for what it held. Both
// come from the first run, before a pool has any blocks kept from earlier. Run it on the device you want
// the answer for. On lavapipe an allocation is a malloc, but on a GPU's driver it's a call into the kernel.
//
//   gfx-alloc-bench [--quick]

#include <vulkan/vulkan.h>

#include "vk_mem_alloc.h"

#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FUNCTIONS(X)                                                                                                     \
	X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties)    \
	X(GetPhysicalDeviceQueueFamilyProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X)                                                                                              \
	X(DestroyDevice) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(CreateImage)     \
	X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) X(AllocateMemory) X(FreeMemory)

static struct {
#define DECLARE(name) PFN_vk##name name;
	FUNCTIONS(DECLARE)
	DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
	PFN_vkGetInstanceProcAddr get;
	VkInstance instance;
	VkPhysicalDevice gpu;
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	VkPhysicalDeviceProperties properties;
	VmaAllocator vma, vmaSmall;
	VmaVulkanFunctions vmaFunctions;
	VmaDeviceMemoryCallbacks vmaCallbacks;
	// How many driver allocations were made, how many are live, and their bytes.
	long allocations, live;
	VkDeviceSize liveBytes, peakBytes;
} V;

enum { OWN, SLAB, VMA, VMA_SMALL, VMA_OWN, METHODS };
static const char* const methodNames[METHODS] = { "own", "slab", "vma", "vma-32M", "vma-own" };
enum { SLAB_MIN = 12, SLAB_MAX = 18, SLAB_BYTES = 2 << 20 };

// The slabs, which are 2 MB allocations, and the free pieces of each power-of-two size in them.
static struct {
	VkDeviceMemory memory[4096];
	int count;
	struct {
		int slab;
		VkDeviceSize offset;
	} pieces[SLAB_MAX - SLAB_MIN + 1][8192];
	int pieceCount[SLAB_MAX - SLAB_MIN + 1];
} S;

struct Object {
	VkBuffer buffer;
	VkImage image;
	VkDeviceMemory memory;
	VmaAllocation allocation;
	VkDeviceSize size;
	// The object's slab piece: slab is the slab's index + 1 (0 for none), then the piece's power of two
	// and offset.
	int slab, piece;
	VkDeviceSize offset;
};

static double now(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double) t.tv_sec * 1e6 + (double) t.tv_nsec / 1e3;
}

static uint32_t memoryType(uint32_t bits) {
	for (uint32_t i = 0; i < V.memory.memoryTypeCount; ++i) {
		if ((bits & (1u << i)) && (V.memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
			return i;
		}
	}
	for (uint32_t i = 0; i < V.memory.memoryTypeCount; ++i) {
		if (bits & (1u << i)) {
			return i;
		}
	}
	return 0;
}

static VkDeviceMemory allocate(VkDeviceSize size, uint32_t type) {
	VkMemoryAllocateInfo const info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, size, type };
	VkDeviceMemory memory = VK_NULL_HANDLE;
	if (V.AllocateMemory(V.device, &info, NULL, &memory) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	++V.allocations, ++V.live;
	V.liveBytes += size;
	V.peakBytes = V.liveBytes > V.peakBytes ? V.liveBytes : V.peakBytes;
	return memory;
}

static void release(VkDeviceMemory memory, VkDeviceSize size) {
	V.FreeMemory(V.device, memory, NULL);
	--V.live;
	V.liveBytes -= size;
}

static void VKAPI_PTR vmaAllocated(VmaAllocator a, uint32_t type, VkDeviceMemory memory, VkDeviceSize size, void* user) {
	(void) a, (void) type, (void) memory, (void) user;
	++V.allocations, ++V.live;
	V.liveBytes += size;
	V.peakBytes = V.liveBytes > V.peakBytes ? V.liveBytes : V.peakBytes;
}

static void VKAPI_PTR vmaFreed(VmaAllocator a, uint32_t type, VkDeviceMemory memory, VkDeviceSize size, void* user) {
	(void) a, (void) type, (void) memory, (void) user;
	--V.live;
	V.liveBytes -= size;
}

static bool slabTake(int piece, uint32_t type, struct Object* o) {
	int const k = piece - SLAB_MIN;
	if (!S.pieceCount[k]) {
		if (S.count == 4096) {
			return false;
		}
		VkDeviceMemory memory = allocate(SLAB_BYTES, type);
		if (!memory) {
			return false;
		}
		int const slab = S.count++;
		S.memory[slab] = memory;
		for (VkDeviceSize at = SLAB_BYTES; at > 0;) {
			at -= (VkDeviceSize) 1 << piece;
			S.pieces[k][S.pieceCount[k]].slab = slab, S.pieces[k][S.pieceCount[k]].offset = at;
			++S.pieceCount[k];
		}
	}
	--S.pieceCount[k];
	o->slab = S.pieces[k][S.pieceCount[k]].slab + 1, o->offset = S.pieces[k][S.pieceCount[k]].offset, o->piece = piece;
	o->memory = S.memory[o->slab - 1];
	return true;
}

static void slabsFree(void) {
	for (int i = 0; i < S.count; ++i) {
		release(S.memory[i], SLAB_BYTES);
	}
	memset(&S, 0, sizeof S);
}

// Makes an image (square RGBA8, about size bytes) or a buffer, and gets its memory the method's way.
static bool make(int method, bool image, VkDeviceSize size, struct Object* o) {
	memset(o, 0, sizeof *o);
	uint32_t side = 1;
	while ((VkDeviceSize) side * side * 4 < size) {
		side *= 2;
	}
	VkBufferCreateInfo const buffer = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size,
		                                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
	VkImageCreateInfo const picture = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { side, side, 1 }, 1, 1,
		                                VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
		                                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
		                                VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
	if (method >= VMA) {
		VmaAllocator const vma = method == VMA_SMALL ? V.vmaSmall : V.vma;
		VmaAllocationCreateInfo const want = { .flags = method == VMA_OWN ? VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT : 0, .usage = VMA_MEMORY_USAGE_AUTO };
		return (image ? vmaCreateImage(vma, &picture, &want, &o->image, &o->allocation, NULL)
		              : vmaCreateBuffer(vma, &buffer, &want, &o->buffer, &o->allocation, NULL)) == VK_SUCCESS;
	}
	VkMemoryRequirements req;
	if (image) {
		if (V.CreateImage(V.device, &picture, NULL, &o->image) != VK_SUCCESS) {
			return false;
		}
		V.GetImageMemoryRequirements(V.device, o->image, &req);
	} else {
		if (V.CreateBuffer(V.device, &buffer, NULL, &o->buffer) != VK_SUCCESS) {
			return false;
		}
		V.GetBufferMemoryRequirements(V.device, o->buffer, &req);
	}
	uint32_t const type = memoryType(req.memoryTypeBits);
	int piece = SLAB_MIN;
	while (((VkDeviceSize) 1 << piece) < req.size || ((VkDeviceSize) 1 << piece) < req.alignment) {
		++piece;
	}
	// Only images go in slabs, as in vkgl. Buffers next to images in a slab would have to respect the GPU's
	// granularity.
	if (method == SLAB && image && piece <= SLAB_MAX) {
		if (!slabTake(piece, type, o)) {
			return false;
		}
	} else {
		o->memory = allocate(req.size, type);
		o->size = req.size;
		if (!o->memory) {
			return false;
		}
	}
	return (image ? V.BindImageMemory(V.device, o->image, o->memory, o->offset) : V.BindBufferMemory(V.device, o->buffer, o->memory, o->offset)) ==
	       VK_SUCCESS;
}

static void destroy(int method, struct Object* o) {
	if (method >= VMA) {
		VmaAllocator const vma = method == VMA_SMALL ? V.vmaSmall : V.vma;
		if (o->image) {
			vmaDestroyImage(vma, o->image, o->allocation);
		} else if (o->buffer) {
			vmaDestroyBuffer(vma, o->buffer, o->allocation);
		}
	} else {
		if (o->image) {
			V.DestroyImage(V.device, o->image, NULL);
		}
		if (o->buffer) {
			V.DestroyBuffer(V.device, o->buffer, NULL);
		}
		if (o->slab) {
			int const k = o->piece - SLAB_MIN;
			S.pieces[k][S.pieceCount[k]].slab = o->slab - 1, S.pieces[k][S.pieceCount[k]].offset = o->offset;
			++S.pieceCount[k];
		} else if (o->memory) {
			release(o->memory, o->size);
		}
	}
	memset(o, 0, sizeof *o);
}

static bool start(void) {
	void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
	library = library ? library : dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
	V.get = library ? (PFN_vkGetInstanceProcAddr) dlsym(library, "vkGetInstanceProcAddr") : NULL;
	PFN_vkCreateInstance createInstance = V.get ? (PFN_vkCreateInstance) V.get(NULL, "vkCreateInstance") : NULL;
	VkApplicationInfo const app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "gfx-alloc-bench", 1, "gfx", 1, VK_API_VERSION_1_1 };
	VkInstanceCreateInfo const info = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
	if (!createInstance || createInstance(&info, NULL, &V.instance) != VK_SUCCESS) {
		return false;
	}
#define LOAD(name) V.name = (PFN_vk##name) V.get(V.instance, "vk" #name);
	FUNCTIONS(LOAD)
#undef LOAD
	VkPhysicalDevice gpus[8];
	uint32_t count = 8;
	V.EnumeratePhysicalDevices(V.instance, &count, gpus);
	for (uint32_t i = 0; i < count; ++i) {
		VkPhysicalDeviceProperties p;
		V.GetPhysicalDeviceProperties(gpus[i], &p);
		if (!V.gpu || p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
			V.gpu = gpus[i], V.properties = p;
		}
	}
	if (!V.gpu) {
		return false;
	}
	V.GetPhysicalDeviceMemoryProperties(V.gpu, &V.memory);
	float const priority = 1.0f;
	VkDeviceQueueCreateInfo const queue = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &priority };
	VkDeviceCreateInfo const device = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &queue, 0, NULL, 0, NULL, NULL };
	if (V.CreateDevice(V.gpu, &device, NULL, &V.device) != VK_SUCCESS) {
		return false;
	}
#define LOAD(name) V.name = (PFN_vk##name) V.GetDeviceProcAddr(V.device, "vk" #name);
	DEVICE_FUNCTIONS(LOAD)
#undef LOAD
	V.vmaFunctions = (VmaVulkanFunctions) { .vkGetInstanceProcAddr = V.get, .vkGetDeviceProcAddr = V.GetDeviceProcAddr };
	V.vmaCallbacks = (VmaDeviceMemoryCallbacks) { vmaAllocated, vmaFreed, NULL };
	return true;
}

// Creates VMA's allocators again, so each way's first run starts with no blocks kept from the last one.
static bool vmaStart(void) {
	VmaAllocatorCreateInfo vma = { .physicalDevice = V.gpu, .device = V.device, .pDeviceMemoryCallbacks = &V.vmaCallbacks,
		                           .pVulkanFunctions = &V.vmaFunctions, .instance = V.instance,
		                           .vulkanApiVersion = V.properties.apiVersion >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0 };
	if (vmaCreateAllocator(&vma, &V.vma) != VK_SUCCESS) {
		return false;
	}
	vma.preferredLargeHeapBlockSize = 32 << 20;
	return vmaCreateAllocator(&vma, &V.vmaSmall) == VK_SUCCESS;
}

static void vmaStop(void) {
	vmaDestroyAllocator(V.vmaSmall);
	vmaDestroyAllocator(V.vma);
}

static int compareDoubles(const void* a, const void* b) {
	double const x = *(const double*) a, y = *(const double*) b;
	return x < y ? -1 : x > y;
}

int main(int argc, char** argv) {
	bool const quick = argc > 1 && !strcmp(argv[1], "--quick");
	if (!start()) {
		fprintf(stderr, "gfx-alloc-bench: no Vulkan device\n");
		return 1;
	}
	printf("%s, Vulkan %u.%u, driver %u; at most %u allocations\n", V.properties.deviceName, VK_VERSION_MAJOR(V.properties.apiVersion),
	       VK_VERSION_MINOR(V.properties.apiVersion), V.properties.driverVersion, V.properties.limits.maxMemoryAllocationCount);
	printf("Microseconds for each object (the best of %d runs); allocations made; memory taken / held, MB\n", quick ? 1 : 3);
	printf("%-7s %-6s %-8s %10s %10s %10s %8s %16s\n", "size", "kind", "way", "make", "destroy", "replace", "allocs", "taken / held");
	static const VkDeviceSize sizes[] = { 4 << 10, 16 << 10, 64 << 10, 256 << 10, 1 << 20, 4 << 20, 16 << 20, 64 << 20 };
	int const sizeCount = quick ? 5 : (int) (sizeof sizes / sizeof *sizes);
	int failed = 0;
	for (int si = 0; si < sizeCount; ++si) {
		VkDeviceSize const size = sizes[si];
		VkDeviceSize const budget = (VkDeviceSize) 256 << 20;
		int const n = quick ? 8 : (int) (budget / size > 512 ? 512 : budget / size < 4 ? 4 : budget / size);
		struct Object* objects = calloc((size_t) n, sizeof *objects);
		for (int image = 1; image >= 0; --image) {
			for (int method = 0; method < METHODS; ++method) {
				int const runs = quick ? 1 : 3;
				double makes[3], destroys[3], replaces[3];
				long allocations = 0;
				VkDeviceSize peak = 0;
				bool ok = vmaStart();
				for (int run = 0; run < runs && ok; ++run) {
					V.allocations = 0, V.peakBytes = V.liveBytes = 0;
					double t = now();
					for (int i = 0; i < n && ok; ++i) {
						ok = make(method, image, size, &objects[i]);
					}
					makes[run] = (now() - t) / n;
					if (!run) {
						allocations = V.allocations, peak = V.peakBytes;
					}
					// Churn: keep the first half and replace one of the others at random, 2n times.
					srand(1);
					t = now();
					for (int i = 0; i < 2 * n && ok; ++i) {
						int const k = n / 2 + rand() % (n - n / 2);
						destroy(method, &objects[k]);
						ok = make(method, image, size, &objects[k]);
					}
					replaces[run] = (now() - t) / (2 * n);
					t = now();
					for (int i = 0; i < n; ++i) {
						destroy(method, &objects[i]);
					}
					destroys[run] = (now() - t) / n;
					slabsFree();
				}
				if (!ok) {
					printf("%-7s %-6s %-8s %s\n", "", image ? "image" : "buffer", methodNames[method], "failed (out of memory or allocations)");
					for (int i = 0; i < n; ++i) {
						destroy(method, &objects[i]);
					}
					slabsFree();
					vmaStop();
					++failed;
					continue;
				}
				vmaStop();
				qsort(makes, (size_t) runs, sizeof *makes, compareDoubles);
				qsort(destroys, (size_t) runs, sizeof *destroys, compareDoubles);
				qsort(replaces, (size_t) runs, sizeof *replaces, compareDoubles);
				char label[16];
				snprintf(label, sizeof label, size >= (1 << 20) ? "%lluM" : "%lluK", (unsigned long long) (size >= (1 << 20) ? size >> 20 : size >> 10));
				char taken[32];
				snprintf(taken, sizeof taken, "%.1f / %.1f", (double) peak / (1 << 20), (double) size * n / (1 << 20));
				printf("%-7s %-6s %-8s %10.2f %10.2f %10.2f %8ld %16s\n", method ? "" : label, image ? "image" : "buffer", methodNames[method], makes[0],
				       destroys[0], replaces[0], allocations, taken);
			}
		}
		free(objects);
	}
	V.DestroyDevice(V.device, NULL);
	V.DestroyInstance(V.instance, NULL);
	return failed ? 1 : 0;
}
