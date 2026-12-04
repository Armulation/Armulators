/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Programs and their pipelines, plus the render passes and framebuffers for a GPU without dynamic
// rendering. A program gets one pipeline for each state and layout it draws with, looked up by a key
// made from both, and made ahead of time on a worker thread when gfxPrepare asks.

#include "vk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- Keys

static uint32_t hashBytes(const void* data, size_t size) {
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < size; ++i) {
		h = (h ^ ((const uint8_t*) data)[i]) * 16777619u;
	}
	return h ? h : 1;
}

// Returns a topology's class (triangles, lines or points). With dynamic state, a pipeline is made for a
// class rather than one topology.
static uint8_t topologyClass(uint8_t t) {
	return t == GFX_LINES || t == GFX_LINE_STRIP ? GFX_LINES : t == GFX_POINTS ? GFX_POINTS : GFX_TRIANGLES;
}

// Builds the key a pipeline is made from. Fields the state's switches turn off are zero, and so are the
// ones set at draw time (dynamic state, and always the stencil masks), so states that only differ there
// share a pipeline.
static void keyOf(const struct VkDev* d, const struct VkProg* p, const struct GfxState* s, const struct GfxLayout* l, bool fetchPass,
                  struct PipeKey* k) {
	memset(k, 0, sizeof *k);
	k->program = p->id;
	for (int i = 0; i < p->specs; ++i) {
		k->specs[i] = s->specs[i];
	}
	if (p->compute) {
		return;
	}
	// With dynamic rendering, a pipeline works with any pass.
	k->fetchPass = fetchPass && !d->dynamicRendering;
	for (int i = 0; i < GFX_TARGETS_MAX; ++i) {
		k->colors[i] = (uint8_t) l->colors[i];
	}
	k->depth = (uint8_t) l->depth;
	k->samples = (uint8_t) (l->samples > 1 ? l->samples : 1);
	bool const depth = l->depth != GFX_FORMAT_NONE && s->depthTest;
	bool const stencil = l->depth == GFX_FORMAT_DEPTH_STENCIL && s->stencil;
	uint8_t* b = k->state;
	b[0] = d->dynamicState ? topologyClass(s->topology) : s->topology;
	// Rasterization order, for a program that reads its target, if this specialization really reads it.
	b[20] = p->fetches && !s->noFetch;
	if (!d->dynamicState) {
		b[1] = s->cull, b[2] = s->clockwise;
		b[3] = depth, b[4] = depth && s->depthWrite, b[6] = depth ? s->depthCompare : 0;
		if (stencil) {
			b[15] = 1, b[16] = s->stencilCompare, b[17] = s->stencilFail, b[18] = s->stencilPass, b[19] = s->stencilDepthFail;
		}
		k->stride = s->stride;
	}
	if (!d->dynamicState2) {
		b[5] = s->depthBias;
	}
	if (!d->dynamicBlend) {
		if (s->blend) {
			b[7] = 1, b[8] = s->colorSrc, b[9] = s->colorDst, b[10] = s->colorOp, b[11] = s->alphaSrc, b[12] = s->alphaDst, b[13] = s->alphaOp;
		}
		b[14] = s->noWrite & 15;
	}
	for (int i = 0; i < GFX_ATTRIBUTES_MAX; ++i) {
		if (s->attributes[i].format != GFX_ATTRIBUTE_NONE) {
			k->attributes[i] = s->attributes[i];
		}
	}
}

// ---- Making pipelines

static const VkFormat attributeFormats[] = {
	[GFX_FLOAT] = VK_FORMAT_R32_SFLOAT,       [GFX_FLOAT2] = VK_FORMAT_R32G32_SFLOAT,     [GFX_FLOAT3] = VK_FORMAT_R32G32B32_SFLOAT,
	[GFX_FLOAT4] = VK_FORMAT_R32G32B32A32_SFLOAT, [GFX_UBYTE4] = VK_FORMAT_R8G8B8A8_UNORM, [GFX_UBYTE4_UINT] = VK_FORMAT_R8G8B8A8_UINT,
	[GFX_SHORT2] = VK_FORMAT_R16G16_SINT,     [GFX_USHORT2] = VK_FORMAT_R16G16_UINT,      [GFX_INT] = VK_FORMAT_R32_SINT,
	[GFX_INT2] = VK_FORMAT_R32G32_SINT,       [GFX_INT4] = VK_FORMAT_R32G32B32A32_SINT,   [GFX_UINT] = VK_FORMAT_R32_UINT,
	[GFX_UINT2] = VK_FORMAT_R32G32_UINT,      [GFX_UINT4] = VK_FORMAT_R32G32B32A32_UINT,
};

static const VkPrimitiveTopology topologies[] = {
	[GFX_TRIANGLES] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, [GFX_TRIANGLE_STRIP] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
	[GFX_TRIANGLE_FAN] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, [GFX_LINES] = VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
	[GFX_LINE_STRIP] = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, [GFX_POINTS] = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
};

VkPrimitiveTopology gvkTopology(uint8_t topology) {
	return topology <= GFX_POINTS ? topologies[topology] : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

static int colorCount(const struct GfxLayout* l) {
	int n = 0;
	while (n < GFX_TARGETS_MAX && l->colors[n] != GFX_FORMAT_NONE) {
		++n;
	}
	return n;
}

// Returns a render pass compatible with the passes the pipeline will draw in. That depends on their
// formats and samples, and on whether their draws read color target 0.
static VkRenderPass compatiblePass(struct VkDev* d, const struct GfxLayout* l, bool fetch) {
	struct PassKey key;
	memset(&key, 0, sizeof key);
	key.fetch = fetch, key.general = fetch;
	for (int i = 0; i < GFX_TARGETS_MAX; ++i) {
		key.formats[i] = l->colors[i] ? d->formats[l->colors[i]] : VK_FORMAT_UNDEFINED;
	}
	key.formats[GFX_TARGETS_MAX] = l->depth ? d->formats[l->depth] : VK_FORMAT_UNDEFINED;
	key.samples = (uint8_t) (l->samples > 1 ? l->samples : 1);
	return gvkRenderPass(d, &key);
}

// Has the driver make a pipeline, possibly on the worker thread. That's safe because nothing it reads
// from d changes after the device is created, and the driver locks the pipeline cache.
static VkPipeline make(struct VkDev* d, const struct VkProg* p, const struct GfxState* s, const struct GfxLayout* l, VkRenderPass pass) {
	VkSpecializationMapEntry entries[GFX_SPECS_MAX];
	for (int i = 0; i < p->specs; ++i) {
		entries[i] = (VkSpecializationMapEntry) { (uint32_t) i, (uint32_t) i * 4, 4 };
	}
	VkSpecializationInfo const spec = { (uint32_t) p->specs, entries, (size_t) p->specs * 4, s->specs };
	VkPipeline pipeline = VK_NULL_HANDLE;
	if (p->compute) {
		VkComputePipelineCreateInfo info = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
			                                 { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, p->modules[0],
			                                   "main", p->specs ? &spec : NULL },
			                                 p->layout, VK_NULL_HANDLE, -1 };
		if (d->vk.CreateComputePipelines(d->device, d->cache, 1, &info, NULL, &pipeline) != VK_SUCCESS) {
			return VK_NULL_HANDLE;
		}
		__atomic_add_fetch(&d->pipelinesMade, 1, __ATOMIC_RELAXED);
		return pipeline;
	}
	struct PipeKey k;
	keyOf(d, p, s, l, false, &k);
	uint8_t const* b = k.state;
	VkPipelineShaderStageCreateInfo const stages[2] = {
		{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, p->modules[0], "main", p->specs ? &spec : NULL },
		{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, p->modules[1], "main", p->specs ? &spec : NULL },
	};
	VkVertexInputAttributeDescription attributes[GFX_ATTRIBUTES_MAX];
	uint32_t attributeCount = 0;
	for (int i = 0; i < GFX_ATTRIBUTES_MAX; ++i) {
		struct GfxVertexAttribute const a = k.attributes[i];
		if (a.format > GFX_ATTRIBUTE_NONE && a.format <= GFX_UINT4) {
			attributes[attributeCount++] = (VkVertexInputAttributeDescription) { a.location, 0, attributeFormats[a.format], a.offset };
		}
	}
	VkVertexInputBindingDescription const binding = { 0, k.stride, VK_VERTEX_INPUT_RATE_VERTEX };
	VkPipelineVertexInputStateCreateInfo const vertices = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, attributeCount ? 1u : 0u,
		                                                    &binding, attributeCount, attributes };
	VkPipelineInputAssemblyStateCreateInfo const assembly = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
		                                                      gvkTopology(b[0]), VK_FALSE };
	VkPipelineViewportStateCreateInfo const viewport = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
	VkPipelineRasterizationStateCreateInfo const raster = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE,
		                                                    VK_POLYGON_MODE_FILL, b[1], b[2] ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE,
		                                                    b[5], 0.0f, 0.0f, 0.0f, 1.0f };
	VkPipelineMultisampleStateCreateInfo const multisample = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0,
		                                                       (VkSampleCountFlagBits) k.samples, VK_FALSE, 0.0f, NULL, VK_FALSE, VK_FALSE };
	// The masks are always dynamic.
	VkStencilOpState const stencil = { b[17], b[18], b[19], b[16], 0, 0, 0 };
	VkPipelineDepthStencilStateCreateInfo const depth = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, b[3], b[4], b[6], VK_FALSE,
		                                                  b[15], stencil, stencil, 0.0f, 1.0f };
	VkPipelineColorBlendAttachmentState blends[GFX_TARGETS_MAX];
	int const colors = colorCount(l);
	for (int i = 0; i < colors; ++i) {
		blends[i] = (VkPipelineColorBlendAttachmentState) { b[7], b[8], b[9], b[10], b[11], b[12], b[13], 15u & ~(unsigned) b[14] };
	}
	// A program that reads its target sees what earlier primitives drew there, without a barrier.
	VkPipelineColorBlendStateCreateInfo const blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL,
		                                                b[20] ? VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT : 0,
		                                                VK_FALSE, VK_LOGIC_OP_COPY, (uint32_t) colors, blends, { 0, 0, 0, 0 } };
	VkDynamicState dynamics[24] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
		                            VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
		                            VK_DYNAMIC_STATE_STENCIL_WRITE_MASK };
	uint32_t dynamicCount = 7;
	if (d->dynamicState) {
		static const VkDynamicState more[] = { VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
			                                   VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
			                                   VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP };
		memcpy(dynamics + dynamicCount, more, sizeof more);
		dynamicCount += (uint32_t) (sizeof more / sizeof *more);
		// Make the stride dynamic only when there's a vertex binding. A program that reads no vertex
		// buffer has none bound, so no stride gets set, and Vulkan won't draw with a dynamic stride that
		// wasn't set.
		if (attributeCount) {
			dynamics[dynamicCount++] = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;
		}
	}
	if (d->dynamicState2) {
		dynamics[dynamicCount++] = VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE;
	}
	// None for a pass without color targets, because setDynamic has nothing to set them for, and a draw
	// needs everything its pipeline leaves dynamic to be set.
	if (d->dynamicBlend && colors) {
		dynamics[dynamicCount++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
		dynamics[dynamicCount++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
		dynamics[dynamicCount++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT;
	}
	VkPipelineDynamicStateCreateInfo const dynamic = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, dynamicCount, dynamics };
	VkFormat formats[GFX_TARGETS_MAX];
	for (int i = 0; i < colors; ++i) {
		formats[i] = d->formats[l->colors[i]];
	}
	VkFormat const depthFormat = l->depth ? d->formats[l->depth] : VK_FORMAT_UNDEFINED;
	VkPipelineRenderingCreateInfo const rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, (uint32_t) colors, formats, depthFormat,
		                                              l->depth == GFX_FORMAT_DEPTH_STENCIL ? depthFormat : VK_FORMAT_UNDEFINED };
	VkGraphicsPipelineCreateInfo const info = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, d->dynamicRendering ? &rendering : NULL, 0, 2, stages,
		                                        &vertices, &assembly, NULL, &viewport, &raster, &multisample, l->depth ? &depth : NULL, &blend,
		                                        &dynamic, p->layout, d->dynamicRendering ? VK_NULL_HANDLE : pass, 0, VK_NULL_HANDLE, -1 };
	if (d->vk.CreateGraphicsPipelines(d->device, d->cache, 1, &info, NULL, &pipeline) != VK_SUCCESS) {
		return VK_NULL_HANDLE;
	}
	__atomic_add_fetch(&d->pipelinesMade, 1, __ATOMIC_RELAXED);
	return pipeline;
}

// ---- The pipeline table and the worker thread

static struct Pipe** find(struct VkDev* d, const struct PipeKey* key, uint32_t hash) {
	uint32_t const mask = (uint32_t) d->pipeCapacity - 1;
	for (uint32_t i = hash & mask;; i = (i + 1) & mask) {
		struct Pipe** slot = &d->pipes[i];
		if (!*slot || ((*slot)->hash == hash && !memcmp(&(*slot)->key, key, sizeof *key))) {
			return slot;
		}
	}
}

// Adds a new pipe to the table, which grows when it's half full. Call with the lock held.
static struct Pipe* insert(struct VkDev* d, const struct PipeKey* key, uint32_t hash) {
	if ((d->pipeCount + 1) * 2 > d->pipeCapacity) {
		int const capacity = d->pipeCapacity * 2;
		struct Pipe** old = d->pipes;
		struct Pipe** more = calloc((size_t) capacity, sizeof *more);
		if (!more) {
			return NULL;
		}
		int const oldCapacity = d->pipeCapacity;
		d->pipes = more, d->pipeCapacity = capacity;
		for (int i = 0; i < oldCapacity; ++i) {
			if (old[i]) {
				*find(d, &old[i]->key, old[i]->hash) = old[i];
			}
		}
		free(old);
	}
	struct Pipe* pipe = calloc(1, sizeof *pipe);
	if (pipe) {
		pipe->key = *key, pipe->hash = hash, pipe->status = PIPE_PENDING;
		*find(d, key, hash) = pipe;
		++d->pipeCount;
	}
	return pipe;
}

static void* work(void* arg) {
	struct VkDev* d = arg;
	pthread_mutex_lock(&d->lock);
	for (;;) {
		while (!d->jobCount && !d->stopping) {
			pthread_cond_wait(&d->changed, &d->lock);
		}
		if (!d->jobCount) {
			break;
		}
		struct Pipe* pipe = d->jobs[0];
		memmove(d->jobs, d->jobs + 1, (size_t) --d->jobCount * sizeof *d->jobs);
		++d->jobsRunning;
		pthread_mutex_unlock(&d->lock);
		VkPipeline const made = make(d, pipe->program, &pipe->state, &pipe->layout, pipe->renderPass);
		pthread_mutex_lock(&d->lock);
		pipe->pipeline = made, pipe->status = made ? PIPE_READY : PIPE_FAILED;
		--d->jobsRunning;
		pthread_cond_broadcast(&d->changed);
	}
	pthread_mutex_unlock(&d->lock);
	return NULL;
}

bool gvkPipelinesStart(struct VkDev* d) {
	d->pipeCapacity = 256;
	d->pipes = calloc((size_t) d->pipeCapacity, sizeof *d->pipes);
	if (!d->pipes) {
		d->pipeCapacity = 0;
		return false;
	}
	pthread_mutex_init(&d->lock, NULL);
	pthread_cond_init(&d->changed, NULL);
	return true;
}

// Waits for the worker thread's jobs to finish. Call with the lock held.
static void drain(struct VkDev* d) {
	while (d->jobCount || d->jobsRunning) {
		pthread_cond_wait(&d->changed, &d->lock);
	}
}

void gvkPipelinesFree(struct VkDev* d) {
	if (!d->pipeCapacity) {
		return;
	}
	pthread_mutex_lock(&d->lock);
	d->stopping = true;
	pthread_cond_broadcast(&d->changed);
	pthread_mutex_unlock(&d->lock);
	if (d->workerStarted) {
		pthread_join(d->worker, NULL);
	}
	for (int i = 0; i < d->pipeCapacity; ++i) {
		if (d->pipes[i]) {
			if (d->pipes[i]->pipeline) {
				d->vk.DestroyPipeline(d->device, d->pipes[i]->pipeline, NULL);
			}
			free(d->pipes[i]);
		}
	}
	free(d->pipes);
	free(d->jobs);
	for (int i = 0; i < d->framebufferCount; ++i) {
		d->vk.DestroyFramebuffer(d->device, d->framebuffers[i].framebuffer, NULL);
	}
	free(d->framebuffers);
	for (int i = 0; i < d->passCount; ++i) {
		d->vk.DestroyRenderPass(d->device, d->passes[i].pass, NULL);
	}
	free(d->passes);
	pthread_mutex_destroy(&d->lock);
	pthread_cond_destroy(&d->changed);
	d->pipeCapacity = 0;
}

VkPipeline gvkPipeline(struct VkDev* d, struct VkProg* p, const struct GfxState* state, const struct GfxLayout* layout, bool fetchPass) {
	static const struct GfxState none = { 0 };
	static const struct GfxLayout nothing = { { 0 }, 0, 0 };
	state = state ? state : &none;
	layout = layout ? layout : &nothing;
	struct PipeKey key;
	keyOf(d, p, state, layout, fetchPass, &key);
	uint32_t const hash = hashBytes(&key, sizeof key);
	pthread_mutex_lock(&d->lock);
	struct Pipe* pipe = *find(d, &key, hash);
	if (pipe) {
		// If it was asked for ahead of time and hasn't been started, take it off the worker's queue and
		// make it here, so a draw waits for its own pipeline and not for every one asked for before it.
		for (int i = 0; pipe->status == PIPE_PENDING && i < d->jobCount; ++i) {
			if (d->jobs[i] == pipe) {
				memmove(&d->jobs[i], &d->jobs[i + 1], (size_t) (d->jobCount - i - 1) * sizeof *d->jobs);
				--d->jobCount;
				pthread_mutex_unlock(&d->lock);
				VkPipeline const taken = make(d, pipe->program, &pipe->state, &pipe->layout, pipe->renderPass);
				pthread_mutex_lock(&d->lock);
				pipe->pipeline = taken, pipe->status = taken ? PIPE_READY : PIPE_FAILED;
				pthread_cond_broadcast(&d->changed);
			}
		}
		// If the worker thread is making it, wait for it.
		while (pipe->status == PIPE_PENDING) {
			pthread_cond_wait(&d->changed, &d->lock);
		}
		pthread_mutex_unlock(&d->lock);
		return pipe->pipeline;
	}
	pipe = insert(d, &key, hash);
	pthread_mutex_unlock(&d->lock);
	if (!pipe) {
		gfxFail(&d->base, "out of memory");
		return VK_NULL_HANDLE;
	}
	VkPipeline const made = make(d, p, state, layout, p->compute || d->dynamicRendering ? VK_NULL_HANDLE : compatiblePass(d, layout, key.fetchPass));
	pthread_mutex_lock(&d->lock);
	pipe->pipeline = made, pipe->status = made ? PIPE_READY : PIPE_FAILED;
	pthread_cond_broadcast(&d->changed);
	pthread_mutex_unlock(&d->lock);
	if (!made) {
		gfxFail(&d->base, "the driver made no pipeline for %s", p->name);
	}
	return made;
}

void gvkPrepare(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout) {
	struct VkDev* d = DEV(device);
	struct VkProg* p = PROG(program);
	static const struct GfxState none = { 0 };
	static const struct GfxLayout nothing = { { 0 }, 0, 0 };
	state = state ? state : &none;
	layout = layout && !p->compute ? layout : &nothing;
	// A program that reads its target draws in a pass marked as fetching, since draws mark the pass before
	// they look up their pipeline. So its pipeline is made for that pass's input attachment, matching the
	// key the draw will look up.
	struct PipeKey key;
	keyOf(d, p, state, layout, p->fetches, &key);
	uint32_t const hash = hashBytes(&key, sizeof key);
	// The render pass is looked up here, on the thread that keeps the cache of them.
	VkRenderPass const pass = p->compute || d->dynamicRendering ? VK_NULL_HANDLE : compatiblePass(d, layout, p->fetches);
	pthread_mutex_lock(&d->lock);
	if (!*find(d, &key, hash)) {
		if (!d->workerStarted) {
			d->workerStarted = !pthread_create(&d->worker, NULL, work, d);
		}
		struct Pipe** more = d->jobCount == d->jobCapacity ? realloc(d->jobs, (size_t) (d->jobCapacity ? d->jobCapacity * 2 : 32) * sizeof *more) : d->jobs;
		struct Pipe* pipe = d->workerStarted && more ? insert(d, &key, hash) : NULL;
		if (more && more != d->jobs) {
			d->jobs = more, d->jobCapacity = d->jobCapacity ? d->jobCapacity * 2 : 32;
		}
		if (pipe) {
			pipe->program = p, pipe->state = *state, pipe->layout = *layout, pipe->renderPass = pass;
			d->jobs[d->jobCount++] = pipe;
			pthread_cond_broadcast(&d->changed);
		}
	}
	pthread_mutex_unlock(&d->lock);
}

// ---- Programs

bool gvkPrepared(GfxDevice* device, GfxProgram* program, const struct GfxState* state, const struct GfxLayout* layout) {
	struct VkDev* d = DEV(device);
	struct VkProg* p = PROG(program);
	static const struct GfxState none = { 0 };
	static const struct GfxLayout nothing = { { 0 }, 0, 0 };
	state = state ? state : &none;
	layout = layout && !p->compute ? layout : &nothing;
	// Look for the pipeline gvkPrepare makes. For a program that reads its target, that's the one for a
	// pass that does.
	struct PipeKey key;
	keyOf(d, p, state, layout, p->fetches, &key);
	uint32_t const hash = hashBytes(&key, sizeof key);
	pthread_mutex_lock(&d->lock);
	struct Pipe* const pipe = *find(d, &key, hash);
	bool const ready = pipe && pipe->status == PIPE_READY;
	pthread_mutex_unlock(&d->lock);
	return ready;
}

GfxProgram* gvkCreateProgram(GfxDevice* device, const struct GfxProgramInfo* info) {
	struct VkDev* d = DEV(device);
	bool const compute = info->compute.words;
	if (compute ? info->vertex.words || info->fragment.words : !info->vertex.words || !info->fragment.words) {
		gfxFail(device, "a program is a vertex and a fragment program, or a compute one");
		return NULL;
	}
	if (info->constantBytes < 0 || info->constantBytes > GFX_CONSTANTS_MAX || (uint32_t) info->constantBytes > d->properties.limits.maxPushConstantsSize ||
	    info->specs < 0 || info->specs > GFX_SPECS_MAX) {
		gfxFail(device, "a program with more constants than gfx has");
		return NULL;
	}
	for (int i = 0; i < GFX_BINDINGS_MAX; ++i) {
		if (info->bindings[i] == GFX_BIND_TARGET && (compute || !d->base.caps.framebufferFetch)) {
			gfxFail(device, "%s reads its target, which needs a fragment program and framebuffer fetch", info->name ? info->name : "a program");
			return NULL;
		}
	}
	struct VkProg* p = calloc(1, sizeof *p);
	if (!p) {
		gfxFail(device, "out of memory");
		return NULL;
	}
	snprintf(p->name, sizeof p->name, "%s", info->name ? info->name : "a program");
	p->compute = compute;
	p->constantBytes = info->constantBytes, p->specs = info->specs;
	memcpy(p->bindings, info->bindings, sizeof p->bindings);
	struct GfxCode const codes[2] = { compute ? info->compute : info->vertex, info->fragment };
	bool ok = true;
	for (int i = 0; i < (compute ? 1 : 2) && ok; ++i) {
		VkShaderModuleCreateInfo m = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, codes[i].size, codes[i].words };
		ok = codes[i].size >= 20 && !(codes[i].size & 3) && d->vk.CreateShaderModule(d->device, &m, NULL, &p->modules[i]) == VK_SUCCESS;
	}
	static const VkDescriptorType types[] = { [GFX_BIND_UNIFORM] = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, [GFX_BIND_STORAGE] = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		                                      [GFX_BIND_TEXTURE] = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		                                      [GFX_BIND_STORAGE_TEXTURE] = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
		                                      [GFX_BIND_TARGET] = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT };
	VkShaderStageFlags const stages = compute ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_ALL_GRAPHICS;
	VkDescriptorSetLayoutBinding bindings[GFX_BINDINGS_MAX];
	uint32_t count = 0;
	for (int i = 0; i < GFX_BINDINGS_MAX; ++i) {
		if (p->bindings[i] == GFX_BIND_TARGET) {
			// Only a fragment program can read an input attachment.
			bindings[count++] = (VkDescriptorSetLayoutBinding) { (uint32_t) i, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
			p->fetches = true;
		} else if (p->bindings[i] > GFX_BIND_NONE && p->bindings[i] <= GFX_BIND_STORAGE_TEXTURE) {
			bindings[count++] = (VkDescriptorSetLayoutBinding) { (uint32_t) i, types[p->bindings[i]], 1, stages, NULL };
		} else {
			p->bindings[i] = GFX_BIND_NONE;
		}
	}
	VkDescriptorSetLayoutCreateInfo set = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
		                                    d->pushDescriptors ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, count, bindings };
	VkPushConstantRange const range = { stages, 0, (uint32_t) p->constantBytes };
	ok = ok && d->vk.CreateDescriptorSetLayout(d->device, &set, NULL, &p->setLayout) == VK_SUCCESS;
	VkPipelineLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &p->setLayout, p->constantBytes ? 1u : 0u, &range };
	ok = ok && d->vk.CreatePipelineLayout(d->device, &layout, NULL, &p->layout) == VK_SUCCESS;
	if (!ok) {
		gvkProgramFree(d, p);
		gfxFail(device, "the driver took none of %s", info->name ? info->name : "a program");
		return NULL;
	}
	p->id = ++d->programs;
	GVK_LINK(d->programList, p);
	return (GfxProgram*) p;
}

void gvkProgramFree(struct VkDev* d, struct VkProg* p) {
	GVK_UNLINK(d->programList, p);
	for (int i = 0; i < 2; ++i) {
		if (p->modules[i]) {
			d->vk.DestroyShaderModule(d->device, p->modules[i], NULL);
		}
	}
	if (p->layout) {
		d->vk.DestroyPipelineLayout(d->device, p->layout, NULL);
	}
	if (p->setLayout) {
		d->vk.DestroyDescriptorSetLayout(d->device, p->setLayout, NULL);
	}
	free(p);
}

void gvkDestroyProgram(GfxDevice* device, GfxProgram* program) {
	struct VkDev* d = DEV(device);
	struct VkProg* p = PROG(program);
	if (!p) {
		return;
	}
	// Its pipelines are destroyed with it, once any being made ahead of time are done.
	pthread_mutex_lock(&d->lock);
	drain(d);
	struct Pipe** old = d->pipes;
	int const capacity = d->pipeCapacity;
	struct Pipe** kept = calloc((size_t) capacity, sizeof *kept);
	if (kept) {
		d->pipes = kept, d->pipeCount = 0;
		for (int i = 0; i < capacity; ++i) {
			if (!old[i]) {
				continue;
			}
			if (old[i]->key.program == p->id) {
				if (old[i]->pipeline) {
					gvkGarbage(d, GARBAGE_PIPELINE, NULL, (uint64_t) old[i]->pipeline);
				}
				free(old[i]);
			} else {
				*find(d, &old[i]->key, old[i]->hash) = old[i];
				++d->pipeCount;
			}
		}
		free(old);
	}
	pthread_mutex_unlock(&d->lock);
	if (d->program == p) {
		d->program = NULL;
	}
	for (int i = 0; i < 2; ++i) {
		if (d->bound.program[i] == p) {
			d->bound.program[i] = NULL, d->bound.pipeline[i] = VK_NULL_HANDLE;
		}
	}
	gvkGarbage(d, GARBAGE_PROGRAM, p, 0);
}

// ---- Render passes and framebuffers (without dynamic rendering)

VkRenderPass gvkRenderPass(struct VkDev* d, const struct PassKey* key) {
	for (int i = 0; i < d->passCount; ++i) {
		if (!memcmp(&d->passes[i].key, key, sizeof *key)) {
			return d->passes[i].pass;
		}
	}
	static const VkAttachmentLoadOp loads[] = { [GFX_LOAD] = VK_ATTACHMENT_LOAD_OP_LOAD, [GFX_CLEAR] = VK_ATTACHMENT_LOAD_OP_CLEAR,
		                                        [GFX_DISCARD] = VK_ATTACHMENT_LOAD_OP_DONT_CARE };
	VkAttachmentDescription attachments[ATTACHMENTS];
	VkAttachmentReference colors[GFX_TARGETS_MAX], depth = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	uint32_t count = 0, colorCount = 0;
	bool hasDepth = false;
	for (int i = 0; i < ATTACHMENTS; ++i) {
		VkFormat const f = key->formats[i];
		if (f == VK_FORMAT_UNDEFINED) {
			continue;
		}
		bool const isDepth = i == GFX_TARGETS_MAX;
		bool const stencil = f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT;
		VkAttachmentLoadOp const load = loads[key->loads[i] <= GFX_DISCARD ? key->loads[i] : 0];
		VkAttachmentStoreOp const store = key->stores[i] ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
		// The attachment starts and ends in the layout it's already in, because commands.c does the layout
		// changes.
		VkImageLayout const layout = (key->general >> i) & 1 ? VK_IMAGE_LAYOUT_GENERAL
		                             : isDepth             ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
		                                                   : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		attachments[count] = (VkAttachmentDescription) { 0, f, (VkSampleCountFlagBits) (key->samples ? key->samples : 1), load, store,
			                                             stencil ? load : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
			                                             stencil ? store : VK_ATTACHMENT_STORE_OP_DONT_CARE, layout, layout };
		if (isDepth) {
			depth = (VkAttachmentReference) { count, layout };
			hasDepth = true;
		} else {
			colors[colorCount++] = (VkAttachmentReference) { count, layout };
		}
		++count;
	}
	// The resolves come after the other attachments: one for each color target, or unused.
	VkAttachmentReference resolves[GFX_TARGETS_MAX];
	bool resolving = false;
	VkAttachmentDescription all[FRAMEBUFFER_VIEWS];
	memcpy(all, attachments, (size_t) count * sizeof *attachments);
	for (uint32_t c = 0; c < colorCount; ++c) {
		resolves[c] = (VkAttachmentReference) { VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED };
		if (key->resolves[c] != VK_FORMAT_UNDEFINED) {
			VkImageLayout const layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			all[count] = (VkAttachmentDescription) { 0, key->resolves[c], VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
				                                     VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, layout, layout };
			resolves[c] = (VkAttachmentReference) { count++, layout };
			resolving = true;
		}
	}
	// In a fetching pass, draws read color 0 where they draw, once the earlier primitives there are done.
	VkAttachmentReference const input = { 0, VK_IMAGE_LAYOUT_GENERAL };
	bool const fetch = key->fetch && colorCount;
	VkSubpassDescription const subpass = { fetch ? VK_SUBPASS_DESCRIPTION_RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS_BIT_EXT : 0,
		                                   VK_PIPELINE_BIND_POINT_GRAPHICS,
		                                   fetch ? 1u : 0u,
		                                   fetch ? &input : NULL,
		                                   colorCount,
		                                   colors,
		                                   resolving ? resolves : NULL,
		                                   hasDepth ? &depth : NULL,
		                                   0,
		                                   NULL };
	VkRenderPassCreateInfo const info = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, count, all, 1, &subpass, 0, NULL };
	VkRenderPass pass = VK_NULL_HANDLE;
	if (d->passCount == d->passCapacity) {
		int const n = d->passCapacity ? d->passCapacity * 2 : 16;
		struct PassEntry* more = realloc(d->passes, (size_t) n * sizeof *more);
		if (!more) {
			return VK_NULL_HANDLE;
		}
		d->passes = more, d->passCapacity = n;
	}
	if (d->vk.CreateRenderPass(d->device, &info, NULL, &pass) != VK_SUCCESS) {
		gfxFail(&d->base, "the driver made no render pass");
		return VK_NULL_HANDLE;
	}
	d->passes[d->passCount++] = (struct PassEntry) { *key, pass };
	return pass;
}

VkFramebuffer gvkFramebuffer(struct VkDev* d, VkRenderPass pass, const VkImageView views[FRAMEBUFFER_VIEWS], int width, int height) {
	for (int i = 0; i < d->framebufferCount; ++i) {
		struct FramebufferEntry* f = &d->framebuffers[i];
		if (f->pass == pass && f->width == width && f->height == height && !memcmp(f->views, views, sizeof f->views)) {
			return f->framebuffer;
		}
	}
	VkImageView attachments[FRAMEBUFFER_VIEWS];
	uint32_t count = 0;
	for (int i = 0; i < FRAMEBUFFER_VIEWS; ++i) {
		if (views[i]) {
			attachments[count++] = views[i];
		}
	}
	if (d->framebufferCount == d->framebufferCapacity) {
		int const n = d->framebufferCapacity ? d->framebufferCapacity * 2 : 16;
		struct FramebufferEntry* more = realloc(d->framebuffers, (size_t) n * sizeof *more);
		if (!more) {
			return VK_NULL_HANDLE;
		}
		d->framebuffers = more, d->framebufferCapacity = n;
	}
	VkFramebufferCreateInfo const info = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, pass, count, attachments, (uint32_t) width, (uint32_t) height, 1 };
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	if (d->vk.CreateFramebuffer(d->device, &info, NULL, &framebuffer) != VK_SUCCESS) {
		gfxFail(&d->base, "the driver made no framebuffer");
		return VK_NULL_HANDLE;
	}
	struct FramebufferEntry* f = &d->framebuffers[d->framebufferCount++];
	f->pass = pass, f->width = width, f->height = height, f->framebuffer = framebuffer;
	memcpy(f->views, views, sizeof f->views);
	return framebuffer;
}

void gvkForgetView(struct VkDev* d, VkImageView view) {
	for (int i = 0; i < d->framebufferCount; ++i) {
		for (int k = 0; k < FRAMEBUFFER_VIEWS; ++k) {
			if (d->framebuffers[i].views[k] == view) {
				gvkGarbage(d, GARBAGE_FRAMEBUFFER, NULL, (uint64_t) d->framebuffers[i].framebuffer);
				d->framebuffers[i--] = d->framebuffers[--d->framebufferCount];
				break;
			}
		}
	}
}
