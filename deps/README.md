# What the app takes from RetroArch

- `libretro-common/`: the files RetroArch's archive reading needs, so the app opens the same `.zip`
  and `.7z` files RetroArch does, and libretro-common's MD5, which rcheevos uses. From RetroArch
  bdba046fa6766380bc2457532f38e589df769aaf (v1.22.2 and fixes). MIT license, stated in each file.
- `7zip/`: the LZMA SDK's decoder, from RetroArch's `deps/7zip` at the same commit. Public domain.
- `rcheevos/`: RetroAchievements' library, v12.3.0 as RetroArch carries it in `deps/rcheevos` at the
  same commit, including RetroArch's `src/rhash/md5.h`. MIT license.

The files are unchanged. Zip support uses the system's zlib. If an emulator's core already has
libretro-common's archive reading, the emulator passes that target to the app instead (`ARCHIVE`).

# What the renderers take

- `glslang/`: glslang 16.5.0, its GLSL front end and SPIR-V back end, which compile the renderers'
  shaders (`cmake/glslang.cmake`; see its README).
- `vulkan/`: the Vulkan headers, 1.4.359 (Khronos' Vulkan-Headers). Apache-2.0 OR MIT.
- `vma/`: AMD's Vulkan Memory Allocator 3.5.0 (github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator,
  tag v3.5.0): `vk_mem_alloc.h` and its `LICENSE.txt` (MIT), unchanged. gfx builds it in `gfx/vk/vma.cpp`.
- `SPIRV-Cross/`: SPIRV-Cross's parser and GLSL backend (tag `vulkan-sdk-1.4.363.0`, Apache-2.0 OR MIT;
  see its README), which `tools/spirv` builds in to write each shader's GLSL for gfx's GL backend. A
  build tool's only: nothing of it is in the cores or the app.

glslang and the Vulkan headers are the files arqN64 and arqPSX carried, unchanged but for glslang's README.
