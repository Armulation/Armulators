/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

// Builds AMD's Vulkan Memory Allocator (deps/vma, MIT). It gets Vulkan's functions from the device's
// vkGetInstanceProcAddr and vkGetDeviceProcAddr (memory.c passes them in), because gfx doesn't call
// any Vulkan function directly.

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include "vk_mem_alloc.h"
