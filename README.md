# Armulators

Code shared by armGBA, armN64 and armPSX.

- `emit/a64`, `emit/x64`, `emit/a32`: header-only AArch64, x86-64 and ARMv7 code generators for the
  recompilers.
- `libretro/`: libretro.h and what a libretro core needs beside its emulator: core options for new
  and old frontends (`options`), soft patches beside the game (`patch`, IPS/UPS/BPS), worker
  threads (`workers`) and stick calibration (`stick`), which learns how far a stick reaches all the
  way round and evens it out to a circle. `link.T` keeps a core's exports to `retro_*`.
- `vkgl/`: the GL that a core's GL renderer uses, done with Vulkan, its shaders compiled by glslang
  (`glslang.cmake`). The core builds it from a copy, with the Vulkan headers and glslang's sources;
  `libretro/vulkan/libretro_vulkan.h` is libretro's Vulkan interface for it.
- `app/`: the standalone app, a libretro core linked into an SDL2 program, with menus, save states,
  rewind, netplay, cheats, achievements, on-screen controls, controller bindings to buttons or stick
  directions (each with an alternate), and core options and controls kept for one game. An emulator
  names it and its systems in an `app.cmake` (with its controller defaults, `APP_PAD` and
  `APP_PAD_ALT`, if they differ) and adds what only it needs through hooks (`app-hooks.h`).
- `package/`: the build recipes for the AppImages (x86-64 and 64-bit ARM) and the Android APK. They
  read the emulator's `app.cmake`, so every emulator's builds are made the same way.
- `deps/`: libretro-common, the LZMA SDK's decoder and rcheevos, as RetroArch carries them (see its
  README).

An emulator takes it as a submodule and adds it with `add_subdirectory`:

```cmake
add_subdirectory(armulators)
target_link_libraries(cpu PRIVATE armulators-emit)
target_link_libraries(core_libretro PRIVATE armulators-libretro)
target_link_options(core_libretro PRIVATE -Wl,--version-script=${ARMULATORS_LINK_SCRIPT})
```

The app is added from the emulator's own CMakeLists.txt, with its core's sources and its hooks:

```cmake
option(EMU_APP "Build the standalone app" OFF)
if(EMU_APP)
	add_subdirectory(armulators)
	armulators_app(emu-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES ${LIBRETRO_SOURCES} app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro LIBS emu)
endif()
```

Hardware frames stay on the GPU when the SDL renderer supports shared GL textures. Vulkan
cores can opt into `libretro/vulkan-present.h` and pass its optional `VkglSharing` interface to
`vkglCreate`. The core exports linear DMA-BUF pictures; the app imports them through EGL, with
explicit Vulkan/foreign queue ownership and GL completion before a slot is reused. This requires
Linux DMA-BUF export/import on the same GPU. Unsupported drivers use CPU presentation; large
uncached downloads use two slots. Screenshots and state thumbnails download on demand, and
recording uses immediate downloads to preserve frame order. RetroArch uses its existing interface.

For reproducible timing, `--benchmark FRAMES CSV game` runs every frame without pacing and
writes run/presentation times and image dimensions. `--benchmark-paced` keeps normal pacing.

Its AppImages are built from the emulator's folder with `armulators/package/appimage/build.sh`, then
`package.sh` beside it, and its APK with `armulators/package/android/build.sh`.

Licensed under the GNU General Public License, version 2 or (at your option) any later version
(`LICENSE`), except `libretro/libretro.h` and `libretro/vulkan/libretro_vulkan.h` (MIT, their own headers),
`app/stb_truetype.h` (public domain or MIT), the fonts in `app/fonts/` (SIL Open Font License 1.1,
`LICENSES/OFL-1.1.txt`) and `deps/` (MIT and public domain, as each file states).
