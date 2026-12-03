/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// gfx on Vulkan: what the backend's files share. device.c creates the device (its own, or one from a
// libretro frontend) and hands the picture over. memory.c has buffers, textures, streams and readbacks,
// pipeline.c has programs, pipelines and render passes, and commands.c records the commands with their
// barriers and submits them. Vulkan is called through a function table per device (built with
// VK_NO_PROTOTYPES), so the backend's own functions use the gvk prefix.
//
// Like the vkgl layers in armN64 and armPSX, images stay in the general layout. The frontend gets them in
// that layout too, so it doesn't change their layout. Work is ordered by a full barrier between one kind
// of work and the next, such as a pass, a copy or a dispatch. Uploads to a texture or buffer that the
// chunk's commands haven't used yet go in a separate command buffer that runs before them (early), so
// the current pass doesn't have to end for them.
//
// Memory comes from AMD's Vulkan Memory Allocator (deps/vma, vma.cpp). Buffers the CPU writes go in
// coherent memory. Readbacks go in cached memory where the GPU has it, and are invalidated before they're
// read, because an Arm SoC reads uncached memory slowly. Transient targets go in lazily allocated memory,
// which tilers have and which the targets never really use up. The memory budget is followed only where
// the driver reports it.
//
// Commands are recorded in turns, with up to TURNS in flight. A turn's resources (command buffers,
// descriptor sets, streams, objects destroyed during it) are reused or freed once its fence signals.
// A turn is submitted in chunks: one each time a pass with draws in it ends, because a tiler only starts
// drawing a pass once it has all of it, and a last one with the fence at gfxFlush. The fence doesn't
// signal until every chunk is done.

#pragma once

#include "../gfx-backend.h"
#include "../gfx-vulkan.h"

#include <pthread.h>

#include "vk_mem_alloc.h"

enum {
	TURNS = GFX_VK_TURNS,
	// The most semaphores to wait for and command buffers a core (frontend.c) can add to one submission.
	CORE_WAITS = 8,
	CORE_BUFFERS = 8,
	// A turn's stream starts at this size and grows to fit what the turn uses. It shrinks again after
	// STREAM_QUIET turns that used less than a quarter of it.
	STREAM_MIN = 1 << 20,
	STREAM_QUIET = 120,
	SETS_PER_POOL = 256,
	PICTURES = 4,
	// Attachment slots for a pass's targets: the colors, then the depth.
	ATTACHMENTS = GFX_TARGETS_MAX + 1,
	// Views in a framebuffer: the attachments, followed by the color targets' resolves.
	FRAMEBUFFER_VIEWS = ATTACHMENTS + GFX_TARGETS_MAX,
};

// ---- Vulkan functions, one table per device

#define GFX_VK_LOADER(X) X(CreateInstance) X(EnumerateInstanceExtensionProperties) X(EnumerateInstanceLayerProperties)
#define GFX_VK_LOADER_OPTIONAL(X) X(EnumerateInstanceVersion)
#define GFX_VK_INSTANCE(X)                                                                                                   \
	X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceMemoryProperties)        \
	X(GetPhysicalDeviceFormatProperties) X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceFeatures)               \
	X(EnumerateDeviceExtensionProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define GFX_VK_INSTANCE_OPTIONAL(X)                                                                                          \
	X(GetPhysicalDeviceFeatures2) X(GetPhysicalDeviceFeatures2KHR) X(CreateDebugUtilsMessengerEXT)                            \
	X(DestroyDebugUtilsMessengerEXT) X(GetPhysicalDeviceSurfaceSupportKHR) X(GetPhysicalDeviceSurfaceCapabilitiesKHR)               \
	X(GetPhysicalDeviceSurfaceFormatsKHR) X(GetPhysicalDeviceSurfacePresentModesKHR) X(DestroySurfaceKHR)
#define GFX_VK_DEVICE(X)                                                                                                     \
	X(GetDeviceQueue) X(DestroyDevice) X(DeviceWaitIdle) X(QueueSubmit) X(CreateCommandPool) X(DestroyCommandPool)            \
	X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CreateFence) X(DestroyFence)     \
	X(WaitForFences) X(ResetFences) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory)       \
	X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) X(CreateImageView) X(DestroyImageView)     \
	X(AllocateMemory) X(FreeMemory) X(MapMemory) X(CreateSampler) X(DestroySampler) X(CreateShaderModule)                     \
	X(DestroyShaderModule) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout)                 \
	X(DestroyPipelineLayout) X(CreateDescriptorPool) X(DestroyDescriptorPool) X(ResetDescriptorPool)                          \
	X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CreateGraphicsPipelines) X(CreateComputePipelines) X(DestroyPipeline)  \
	X(CreatePipelineCache) X(DestroyPipelineCache) X(GetPipelineCacheData) X(CreateRenderPass) X(DestroyRenderPass)           \
	X(CreateFramebuffer) X(DestroyFramebuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindPipeline)                    \
	X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdBindVertexBuffers) X(CmdBindIndexBuffer) X(CmdDraw) X(CmdDrawIndexed)    \
	X(CmdDispatch) X(CmdSetViewport) X(CmdSetScissor) X(CmdSetBlendConstants) X(CmdSetStencilReference) X(CmdSetDepthBias)     \
	X(CmdClearAttachments) X(CmdPipelineBarrier) X(CmdCopyBuffer) X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer)             \
	X(CmdCopyImage) X(CmdBlitImage) X(CmdResolveImage) X(CmdClearColorImage) X(CmdClearDepthStencilImage) X(CreateSemaphore) X(DestroySemaphore)     \
	X(GetFenceStatus) X(CreateQueryPool) X(DestroyQueryPool) X(CmdResetQueryPool) X(CmdWriteTimestamp) X(GetQueryPoolResults)
#define GFX_VK_DEVICE_OPTIONAL(X)                                                                                            \
	X(CmdPushDescriptorSetKHR) X(CmdBeginRendering) X(CmdEndRendering) X(CmdSetStencilCompareMask) X(CmdSetStencilWriteMask)  \
	X(CreateSwapchainKHR) X(DestroySwapchainKHR) X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) X(QueuePresentKHR)
// Extended dynamic state 1 and 2 (core in 1.3, loaded under the core name or the EXT one), and the
// blend functions from extended dynamic state 3.
#define GFX_VK_DYNAMIC(X)                                                                                                    \
	X(CmdSetCullMode) X(CmdSetFrontFace) X(CmdSetPrimitiveTopology) X(CmdSetDepthTestEnable) X(CmdSetDepthWriteEnable)        \
	X(CmdSetDepthCompareOp) X(CmdSetStencilTestEnable) X(CmdSetStencilOp) X(CmdBindVertexBuffers2) X(CmdSetDepthBiasEnable)
#define GFX_VK_DYNAMIC_BLEND(X) X(CmdSetColorBlendEnableEXT) X(CmdSetColorBlendEquationEXT) X(CmdSetColorWriteMaskEXT)

struct VkFunctions {
#define GFX_VK_DECLARE(name) PFN_vk##name name;
	GFX_VK_LOADER(GFX_VK_DECLARE)
	GFX_VK_LOADER_OPTIONAL(GFX_VK_DECLARE)
	GFX_VK_INSTANCE(GFX_VK_DECLARE)
	GFX_VK_INSTANCE_OPTIONAL(GFX_VK_DECLARE)
	GFX_VK_DEVICE(GFX_VK_DECLARE)
	GFX_VK_DEVICE_OPTIONAL(GFX_VK_DECLARE)
	GFX_VK_DYNAMIC(GFX_VK_DECLARE)
	GFX_VK_DYNAMIC_BLEND(GFX_VK_DECLARE)
#undef GFX_VK_DECLARE
};

// ---- Objects (what gfx.h's GfxBuffer and the other handles really are)

struct VkBuf {
	VkBuffer buffer;
	VmaAllocation allocation;
	VkDeviceSize size;
	uint8_t* map;
	// The last chunk that used it, and the last chunk whose early copies wrote to it.
	uint64_t used, early;
	// Links in the list of the renderer's buffers and readbacks. Anything still listed is freed with the
	// device.
	struct VkBuf *prev, *next;
};

struct VkTex {
	VkImage image;
	VkImageView view;
	VkFormat vkFormat;
	enum GfxFormat format;
	VkImageAspectFlags aspect;
	int width, height, samples;
	unsigned usage;
	VmaAllocation allocation;
	uint64_t used, early;
	struct VkTex *prev, *next;
	// layout is the layout the commands recorded so far leave it in (see "Layouts" in commands.c).
	// fixed marks a core's image, which always stays in the layout the core gave it. owns says which
	// parts the device destroys; it doesn't own a swapchain's image or a core's view.
	VkImageLayout layout;
	bool fixed;
	uint8_t owns;
};

// A texture and the layout a command needs it in.
struct VkUse {
	struct VkTex* t;
	VkImageLayout layout;
};
// USE_LOCAL_READ is for a color target that the pass's draws also read where they draw (GFX_BIND_TARGET).
enum { USE_SAMPLED, USE_STORAGE, USE_TARGET, USE_FROM, USE_INTO, USE_PRESENT, USE_GENERAL, USE_LOCAL_READ };
// Room for textures whose layout changes at the next barrier (a pass's targets that can be sampled, once
// the pass ends).
enum { PENDING_MAX = 16 };

enum { OWNS_IMAGE = 1, OWNS_VIEW = 2, SWAP_IMAGES = 8 };

struct VkProg {
	uint32_t id;
	bool compute;
	// Vertex and fragment, or compute alone.
	VkShaderModule modules[2];
	enum GfxBindingType bindings[GFX_BINDINGS_MAX];
	VkDescriptorSetLayout setLayout;
	VkPipelineLayout layout;
	int constantBytes, specs;
	// Set if it reads its pass's color target 0 (GFX_BIND_TARGET). Its pipelines then access that target
	// in rasterization order.
	bool fetches;
	char name[64];
	struct VkProg *prev, *next;
};

// Linked lists of created objects (the renderer's buffers and readbacks, all textures, all programs),
// using each object's own prev and next. Anything still listed is freed with the device.
#define GVK_LINK(head, node)                 \
	do {                                     \
		(node)->prev = NULL;                 \
		(node)->next = (head);               \
		if (head) {                          \
			(head)->prev = (node);           \
		}                                    \
		(head) = (node);                     \
	} while (0)
#define GVK_UNLINK(head, node)                       \
	do {                                             \
		if ((node)->prev) {                          \
			(node)->prev->next = (node)->next;       \
		} else if ((head) == (node)) {               \
			(head) = (node)->next;                   \
		}                                            \
		if ((node)->next) {                          \
			(node)->next->prev = (node)->prev;       \
		}                                            \
		(node)->prev = (node)->next = NULL;          \
	} while (0)

struct VkRead {
	struct VkBuf buffer;
	// The turn whose commands read into it, or 0 if none.
	uint64_t serial;
};

// A timer's times, two timestamps each, in a ring of GFX_TIMES starting at first. serial and chunk hold
// the turn and chunk each time was stopped in. While the timer runs, the slot after them is the one
// being timed.
struct VkTimer {
	VkQueryPool pool;
	int first, count;
	bool running;
	uint64_t serial[GFX_TIMES], chunk[GFX_TIMES];
	struct VkTimer *prev, *next;
};

// ---- Pipelines

// Everything a pipeline is made from. Padding is zeroed so keys can be compared as bytes.
struct PipeKey {
	uint32_t program;
	uint8_t colors[GFX_TARGETS_MAX], depth, samples;
	// Set for a render pass whose draws read its color target 0 (framebuffer fetch). That pass also has
	// the target as an input attachment, so without dynamic rendering it's a different render pass and
	// pipelines for one aren't compatible with the other.
	uint8_t fetchPass;
	// GfxState's fixed-function fields, with any that other fields turn off set to zero.
	uint8_t state[22];
	uint16_t stride;
	struct GfxVertexAttribute attributes[GFX_ATTRIBUTES_MAX];
	uint32_t specs[GFX_SPECS_MAX];
};

enum { PIPE_PENDING, PIPE_READY, PIPE_FAILED };

struct Pipe {
	struct PipeKey key;
	uint32_t hash;
	VkPipeline pipeline;
	int status;
	// What a pending pipeline (from gfxPrepare) is made from. Its render pass is found in advance so the
	// worker thread doesn't have to look for one.
	struct VkProg* program;
	struct GfxState state;
	struct GfxLayout layout;
	VkRenderPass renderPass;
};

struct PassKey {
	VkFormat formats[ATTACHMENTS];
	uint8_t samples;
	uint8_t loads[ATTACHMENTS], stores[ATTACHMENTS];
	// Attachments used in the general layout instead of the attachment layout (a storage texture, or one
	// the pass also samples).
	uint8_t general;
	// Attachment 0 is also read where it's drawn (framebuffer fetch). It is then an input attachment as
	// well, in the general layout, and accessed in rasterization order.
	uint8_t fetch;
	// Formats of the color targets' resolves (undefined where there is none), which come after the other
	// attachments. A pass with one subpass stays compatible with pipelines made for a pass without them.
	VkFormat resolves[GFX_TARGETS_MAX];
};

struct PassEntry {
	struct PassKey key;
	VkRenderPass pass;
};

struct FramebufferEntry {
	VkRenderPass pass;
	VkImageView views[FRAMEBUFFER_VIEWS];
	int width, height;
	VkFramebuffer framebuffer;
};

// ---- Turns

enum { GARBAGE_BUFFER, GARBAGE_TEXTURE, GARBAGE_FRAMEBUFFER, GARBAGE_PIPELINE, GARBAGE_PROGRAM, GARBAGE_QUERIES };

struct Garbage {
	int kind;
	void* object;
	uint64_t handle;
};

struct Turn {
	VkCommandPool pool;
	VkCommandBuffer* buffers;
	int bufferCount, buffersUsed;
	VkFence fence;
	bool submitted;
	uint64_t serial;
	VkDescriptorPool* pools;
	int poolCount, poolsUsed;
	// The turn's streams. The first is kept from turn to turn, and more are made as it fills. Then the
	// bytes the turn took from all of them, the size to make the next first stream, and how many turns in
	// a row used little of it.
	struct VkBuf** streams;
	int streamCount;
	size_t streamUsed, streamTotal, streamWant;
	int streamQuiet;
	struct Garbage* garbage;
	int garbageCount, garbageCapacity;
};

struct Slot {
	enum GfxBindingType type;
	struct VkBuf* buffer;
	VkDeviceSize offset, size;
	struct VkTex* texture;
	struct GfxSampler sampler;
};

// ---- The device

struct VkDev {
	struct GfxDevice base;
	struct VkFunctions vk;
	struct GfxVkOptions options;
	char cacheDirectory[1024];
	void* library;
	bool own;
	PFN_vkGetInstanceProcAddr getInstanceProcAddr;
	// The Vulkan version both the instance and the device support, for VMA. It's 1.0 on a frontend's
	// device, because its instance's version isn't known. memoryBudget is whether the device has
	// VK_EXT_memory_budget.
	uint32_t apiVersion;
	bool memoryBudget;
	VkInstance instance;
	VkDebugUtilsMessengerEXT messenger;
	VkPhysicalDevice gpu;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkPhysicalDeviceProperties properties;
	VkPhysicalDeviceMemoryProperties memory;
	VkFormat formats[GFX_FORMATS];
	bool dynamicRendering, pushDescriptors;
	// VK_KHR_dynamic_rendering_local_read. With it and rasterization order, a draw can read the target it
	// draws into (framebufferFetch in gfxCaps).
	bool localRead;
	// Extended dynamic state 1 (cull, front face, topology within its class, depth and stencil tests,
	// vertex stride), 2 (depth bias enable) and 3's blend state (enable, equation, write mask).
	// dynamicCore says whether they're core (1.3) or EXT, which decides the function names.
	bool dynamicState, dynamicState2, dynamicBlend, dynamicCore;
	int validationErrors;
	bool lost;

	// A libretro frontend's device, and the pictures handed to it (one for each frame it has in flight).
	const struct retro_hw_render_interface_vulkan* frontend;
	struct {
		struct VkTex* texture;
		struct retro_vulkan_image image;
	} pictures[PICTURES];
	int picture;
	// A core this device acts as the frontend for (frontend.c): what the core is given, and what it asks
	// the next submission to include.
	struct VkCore* core;

	VkPipelineCache cache;
	VmaAllocator allocator;
	VkSampler samplers[2][3][3];

	struct Turn turns[TURNS];
	int turn;
	// Serial numbers of the current turn and chunk.
	uint64_t serial, chunk;
	VkCommandBuffer cb, early;
	// Set when the next command has to wait for the ones before it.
	bool barrierNeeded;
	int chunkDraws;
	// Textures to move to the layout they're read in at the next barrier on the chunk's command buffer
	// (a pass's targets that can be sampled, once the pass ends).
	struct VkTex* pending[PENDING_MAX];
	int pendingCount;

	// The current pass. It's open from gfxBeginPass to gfxEndPass. It's begun once its first Vulkan render
	// pass starts, at the first draw or clear, so whatever that draw samples changes layout before it.
	// It's active while a Vulkan render pass is running, and not while something outside the pass has
	// ended it for a moment. general has the targets the pass also samples, and local has the ones its
	// draws read where they draw (GFX_BIND_TARGET), which are in the local read layout.
	struct {
		bool open, begun, active, discards, warned;
		unsigned general, local;
		struct GfxPass desc;
		struct VkTex* textures[ATTACHMENTS];
		// The color targets' resolves (GfxPass.resolves), and the area of the targets the pass covers.
		struct VkTex* resolves[GFX_TARGETS_MAX];
		VkRect2D area;
		int width, height;
		struct GfxLayout layout;
	} pass;

	// What the next draws and dispatches use, and what the command buffer has bound ([0] graphics,
	// [1] compute).
	struct VkProg* program;
	struct GfxState state;
	struct Slot slots[GFX_BINDINGS_MAX];
	uint32_t slotsVersion, constantsVersion, stateVersion;
	uint8_t constants[GFX_CONSTANTS_MAX];
	GfxRef vertices, indices;
	bool wide;
	VkViewport viewport;
	VkRect2D scissor;
	float blendColor[4], depthBias[2];
	uint32_t stencilReference;
	struct {
		VkPipeline pipeline[2];
		struct VkProg* program[2];
		uint32_t slotsVersion[2], constantsVersion[2], stateVersion[2];
		bool viewport, scissor, blendColor, stencilReference, depthBias, vertices, indices;
		// Whether the dynamic parts of the state (extended dynamic state and the stencil masks) have been
		// set for this pass.
		bool dynamic;
		// What the command buffer's dynamic state was last set to. known has a DYNAMIC_ bit for each part
		// that's been set, and setDynamic only sets what differs. stride is the stride the vertex buffer
		// was bound with.
		struct {
			uint32_t known;
			uint32_t cull, front, topology, depthTest, depthWrite, depthCompare, stencilTest, stencilOp[4], depthBias;
			uint32_t colors, blend, equation[6], mask, stencilRead, stencilWrite;
		} set;
		VkDeviceSize stride;
		// With push descriptors, what each binding was last pushed with, for the program layout in
		// pushedLayout (VK_NULL_HANDLE if not known). A draw pushes only the bindings that changed and the
		// others keep theirs. This is forgotten when a texture or buffer is destroyed, because its handle
		// may come back for a different object.
		VkPipelineLayout pushedLayout[2];
		struct Pushed {
			VkDescriptorType type;
			VkBuffer buffer;
			VkDeviceSize offset, range;
			VkSampler sampler;
			VkImageView view;
			VkImageLayout layout;
		} pushed[2][GFX_BINDINGS_MAX];
	} bound;
	int pipelinesMade;
	// For writing the pipeline cache to disk while the device is alive (gvkCacheMaybeSave): the value of
	// pipelinesMade when the cache was last written and when it last changed, and the times of both in
	// seconds.
	int cacheSavedMade, cacheSeenMade;
	double cacheSavedTime, cacheChangedTime;

	// Pipelines, looked up by key. They're kept as pointers so a pending one doesn't move. jobs has the
	// ones gfxPrepare asked for, which the worker thread makes.
	pthread_mutex_t lock;
	pthread_cond_t changed;
	struct Pipe** pipes;
	int pipeCapacity, pipeCount;
	struct Pipe** jobs;
	int jobCount, jobCapacity, jobsRunning;
	pthread_t worker;
	bool workerStarted, stopping;
	uint32_t programs;

	struct PassEntry* passes;
	int passCount, passCapacity;
	struct FramebufferEntry* framebuffers;
	int framebufferCount, framebufferCapacity;

	// For a window: its surface, the queue that presents to it, the swapchain and its images, the
	// semaphores that acquire signals and present waits for, and the acquired image.
	VkSurfaceKHR surface;
	VkQueue presentQueue;
	uint32_t presentFamily;
	VkSwapchainKHR swapchain;
	struct VkTex* swapImages[SWAP_IMAGES];
	uint32_t swapCount, swapIndex, acquireNext;
	VkSemaphore acquired[SWAP_IMAGES + 1], rendered[SWAP_IMAGES];
	bool swapAcquired;
	// Set when the display was rotated from the swapchain's transform when the swapchain was made, so the
	// compositor rotates the picture (on Android, a portrait panel shown in landscape).
	bool swapTurned;
	// What the next submission waits for (an acquired image), and what the next turn's last submission
	// signals.
	VkSemaphore waitNext;
	VkSemaphore signals[4];
	int signalCount;
	pthread_mutex_t queueLock;

	struct VkTex* dummyTexture;
	struct VkBuf* dummyBuffer;
	struct VkBuf* buffers;
	struct VkTex* textures;
	struct VkProg* programList;
	struct VkTimer* timers;
	// Mask of the valid bits in a timestamp.
	uint64_t timestampMask;
};

#define DEV(device) ((struct VkDev*) (device))
#define BUF(buffer) ((struct VkBuf*) (buffer))
#define TEX(texture) ((struct VkTex*) (texture))
#define PROG(program) ((struct VkProg*) (program))
#define READ(readback) ((struct VkRead*) (readback))

// device.c
bool gvkCommon(struct VkDev* d, char* error, size_t errorSize);

// memory.c
// Kinds of buffer memory: GPU-only, written by the CPU (coherent), and read back (cached where the GPU
// has it).
enum { MEMORY_GPU, MEMORY_UPLOAD, MEMORY_READBACK };
bool gvkMemoryStart(struct VkDev* d);
void gvkMemoryFree(struct VkDev* d);
bool gvkBufferMake(struct VkDev* d, struct VkBuf* b, VkDeviceSize size, VkBufferUsageFlags usage, int memory);
void gvkBufferFree(struct VkDev* d, struct VkBuf* b);
struct VkTex* gvkTextureMake(struct VkDev* d, const struct GfxTextureInfo* info);
void gvkTextureFree(struct VkDev* d, struct VkTex* t);
VkSampler gvkSampler(struct VkDev* d, struct GfxSampler s);
GfxBuffer* gvkCreateBuffer(GfxDevice* device, const struct GfxBufferInfo* info);
void gvkDestroyBuffer(GfxDevice* device, GfxBuffer* buffer);
void* gvkMapBuffer(GfxDevice* device, GfxBuffer* buffer);
void gvkUpdateBuffer(GfxDevice* device, GfxBuffer* buffer, size_t offset, const void* data, size_t size);
void* gvkStream(GfxDevice* device, size_t size, size_t align, GfxRef* ref);
void gvkCopyBuffer(GfxDevice* device, GfxRef to, GfxRef from, size_t size);
GfxTexture* gvkCreateTexture(GfxDevice* device, const struct GfxTextureInfo* info);
void gvkDestroyTexture(GfxDevice* device, GfxTexture* texture);
void gvkUploadTexture(GfxDevice* device, GfxTexture* texture, int x, int y, int width, int height, const void* pixels, size_t pitch);
void gvkCopyTexture(GfxDevice* device, GfxTexture* to, int toX, int toY, GfxTexture* from, int fromX, int fromY, int width, int height);
void gvkResolveTexture(GfxDevice* device, GfxTexture* to, GfxTexture* from, int x, int y, int width, int height);
void gvkBlitTexture(GfxDevice* device, GfxTexture* to, const int toRect[4], GfxTexture* from, const int fromRect[4], enum GfxFilter filter);
void gvkClearTexture(GfxDevice* device, GfxTexture* texture, const float value[4]);
struct GfxMemoryUse gvkMemoryUse(GfxDevice* device);
void gvkStreamsRenew(struct VkDev* d, struct Turn* t);
GfxReadback* gvkCreateReadback(GfxDevice* device, size_t size);
void gvkDestroyReadback(GfxDevice* device, GfxReadback* readback);
void gvkReadTexture(GfxDevice* device, GfxReadback* readback, GfxTexture* texture, int x, int y, int width, int height);
void gvkReadBuffer(GfxDevice* device, GfxReadback* readback, GfxRef ref, size_t size);
const void* gvkReadbackWait(GfxDevice* device, GfxReadback* readback);

// pipeline.c
bool gvkPipelinesStart(struct VkDev* d);
void gvkPipelinesFree(struct VkDev* d);
// fetchPass is set for a pass whose draws read its color target 0.
VkPipeline gvkPipeline(struct VkDev* d, struct VkProg* p, const struct GfxState* state, const struct GfxLayout* layout, bool fetchPass);
VkPrimitiveTopology gvkTopology(uint8_t topology);
VkRenderPass gvkRenderPass(struct VkDev* d, const struct PassKey* key);
VkFramebuffer gvkFramebuffer(struct VkDev* d, VkRenderPass pass, const VkImageView views[FRAMEBUFFER_VIEWS], int width, int height);
void gvkForgetView(struct VkDev* d, VkImageView view);
void gvkProgramFree(struct VkDev* d, struct VkProg* p);
GfxProgram* gvkCreateProgram(GfxDevice* device, const struct GfxProgramInfo* info);
void gvkDestroyProgram(GfxDevice* device, GfxProgram* program);
void gvkPrepare(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout);
bool gvkPrepared(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout);

// present.c
void gvkSwapchainFree(struct VkDev* d);
void gvkLockQueue(struct VkDev* d);
void gvkUnlockQueue(struct VkDev* d);

// frontend.c
// Adds what the core asked the next submission for: its semaphores to waits (with their stages in
// stages), its command buffers to buffers, and, for the turn's last submission, its semaphore to the
// signals.
void gvkCoreTake(struct VkDev* d, bool last, VkSemaphore* waits, VkPipelineStageFlags* stages, uint32_t* waitCount, VkCommandBuffer* buffers,
                 uint32_t* bufferCount);
void gvkCoreFree(struct VkDev* d);

// commands.c
bool gvkTurnsStart(struct VkDev* d);
void gvkTurnsFree(struct VkDev* d);
void gvkGarbage(struct VkDev* d, int kind, void* object, uint64_t handle);
VkCommandBuffer gvkMain(struct VkDev* d);
void gvkCacheMaybeSave(struct VkDev* d);
VkCommandBuffer gvkTransfer(struct VkDev* d);
VkCommandBuffer gvkTransferUsing(struct VkDev* d, const struct VkUse* uses, int n);
VkCommandBuffer gvkTransferInto(struct VkDev* d, uint64_t* used, uint64_t* early);
VkCommandBuffer gvkTransferIntoTexture(struct VkDev* d, struct VkTex* t);
void gvkTransferDone(struct VkDev* d, VkCommandBuffer cb, struct VkTex* t);
void gvkFullBarrier(struct VkDev* d, VkCommandBuffer cb);
VkImageLayout gvkLayoutFor(const struct VkTex* t, int use);
void gvkBarrier(struct VkDev* d, VkCommandBuffer cb, const struct VkUse* uses, int n, bool wanted);
void gvkForgetPending(struct VkDev* d, const struct VkTex* t);
void gvkWaitTurn(struct VkDev* d, uint64_t serial);
void gvkBeginPass(GfxDevice* device, const struct GfxPass* pass);
void gvkEndPass(GfxDevice* device);
void gvkViewport(GfxDevice* device, float x, float y, float width, float height);
void gvkScissor(GfxDevice* device, int x, int y, int width, int height);
void gvkBlendColor(GfxDevice* device, const float color[4]);
void gvkStencilReference(GfxDevice* device, int reference);
void gvkDepthBias(GfxDevice* device, float constant, float slope);
void gvkClearRect(GfxDevice* device, int target, int x, int y, int width, int height, const float value[4]);
void gvkUse(GfxDevice* device, GfxProgram* program, const struct GfxState* state);
void gvkConstants(GfxDevice* device, const void* data, int size);
void gvkBindBuffer(GfxDevice* device, int binding, GfxRef ref, size_t size);
void gvkBindTexture(GfxDevice* device, int binding, GfxTexture* texture, struct GfxSampler sampler);
void gvkBindStorageTexture(GfxDevice* device, int binding, GfxTexture* texture);
void gvkBindVertices(GfxDevice* device, GfxRef ref);
void gvkBindIndices(GfxDevice* device, GfxRef ref, bool wide);
void gvkDraw(GfxDevice* device, int vertices, int first);
void gvkDrawIndexed(GfxDevice* device, int indices, int first, int vertexOffset);
void gvkDispatch(GfxDevice* device, int x, int y, int z);
GfxTimer* gvkCreateTimer(GfxDevice* device);
void gvkTimerFree(struct VkDev* d, struct VkTimer* t);
void gvkDestroyTimer(GfxDevice* device, GfxTimer* timer);
void gvkTimerStart(GfxDevice* device, GfxTimer* timer);
void gvkTimerStop(GfxDevice* device, GfxTimer* timer);
bool gvkTimerTake(GfxDevice* device, GfxTimer* timer, uint64_t* nanoseconds);
void gvkFlush(GfxDevice* device);
void gvkFinish(GfxDevice* device);
