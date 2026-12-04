# Arqulators

Code shared by the Arqulation emulators: arqATR, arqGBA, arqGEN, arqN64, arqNES, arqPSX, arqSAT and arqSNES.

`docs/STRUCTURE.md` says what goes here and what stays in an emulator, how a shared chip is written,
the modes, how hardware behaviour is decided, and how shared code is changed.

- `emit/a64`, `emit/x64`, `emit/a32`: header-only AArch64, x86-64 and ARMv7 code generators for the
  recompilers (the ARMv7 one also for ARMv6, the 3DS's). `emit/a64emit.h` is another AArch64 generator,
  counted in instructions, that arqSAT's and arqGEN's SH-2 recompilers are written in, and
  `emit/x64a64.h` its operations as x86-64 code, so those recompilers run on x86-64 as they are.
- `common/crc32.h`: the CRC-32 (zip's, PNG's and the game databases'), header-only; `common/sha256.h`:
  SHA-256, for knowing a dump by its hash (arqGEN, arqSNES), header-only; `common/md5.h`: MD5, for tables
  keyed by it (arqATR, arqSAT), header-only.
- `gb/`: arqGB, arqGBA's Game Boy and Game Boy Color core, which arqSNES's Super Game Boy runs too
  (`arqulators-gb`).
- `cpu/arm`: the ARM7TDMI's exact interpreter and decoder, from arqGBA (`arqulators-arm`): include files the
  emulator builds with its bus defined as macros, so the bus is inlined (`arm.h` lists the CPU's state and
  the include files, `arm-step.inc` the bus macros).
- `disc/`: compact discs, for arqGEN, arqPSX and arqSAT (`arqulators-disc`). `disc.h` reads .cue/.bin (with
  WAV, Ogg Vorbis, FLAC or MP3 tracks, and REM LOOP points), .ccd/.img (and .sub), .iso, .mds, .ecm, .chd and
  a PlayStation .pbp, .m3u lists of them, their tables of contents and their subchannel, each track's layout
  for an emulator with its own model of the disc (arqGEN), with the PlayStation's own handling (Mode 1 read as
  Mode 2 Form 1, a LibCrypt .sbi, a .ppf) for arqPSX. `archive.h` opens a disc in a .zip or .7z one of four
  ways: read in place (`inplace.c`, through points kept every 2 MiB), or unpacked into RAM, into RAM
  LZ4-compressed, or to storage (`unpack.c`). `inplace.c` alone is `arqulators-zip`, for other files a game
  brings in its zip (arqSNES's MSU-1 tracks). `discaudio.h` decodes the compressed audio tracks as they're
  read (`arqulators-discaudio`).
- `libretro/`: libretro.h and what a libretro core needs beside its emulator: core options for new
  and old frontends (`options`), soft patches beside the game (`patch`, IPS/UPS/BPS), worker
  threads (`workers`), stick calibration (`stick`), which learns how far a stick reaches all the
  way round and evens it out to a circle, files read whole or from the system folder and a game that
  didn't load reported (`files`), and the NTSC and PAL composite and S-Video filter arqGEN and arqSNES
  draw with (`composite`), and what the emulators' old arm names left (`migrate`): the first time an
  emulator runs by its new name, RetroArch's armGBA options, overrides and remaps, the saves and
  states it sorted into armGBA folders, the core's own armGBA files in the system and save folders,
  and the app's ~/.config/armgba and ~/.local/share/armgba are copied to the new names, the options'
  armgba_ keys given arq_gba_ ones. The old files stay, and nothing already there is written over.
  `link.T` keeps a core's exports to `retro_*`. `arqulators-archive` is
  RetroArch's archive reading (libretro-common and the 7z decoder), for games in a .zip or .7z.
- `tools/`: `retrorun` and `lrshot`, which run any libretro core headless and save its pictures (lrshot
  also on OpenGL ES, for cores that draw on the GPU), for an emulator's checks and comparisons. An
  emulator that sets `ARQULATORS_TOOLS` gets them in its build folder.
- `app/`: the standalone app, a libretro core linked into an SDL2 program, with menus, save states,
  rewind, netplay, cheats, achievements, on-screen controls, controller bindings to buttons or stick
  directions (each with an alternate), and core options and controls kept for one game. An emulator
  names it and its systems in an `app.cmake` (with its controller defaults, `APP_PAD` and
  `APP_PAD_ALT`, if they differ) and adds what only it needs through hooks (`app-hooks.h`).
  Each emulator has its own accent color (`APP_ACCENT`), which its icons' "ARQ" is drawn in too:
  arqGBA Blue, arqSNES Purple, arqNES Red, arqN64 Green, arqPSX Gray, arqSAT Brown, arqGEN Cyan,
  arqATR Yellow and arqJAG Orange.
- `package/`: the build recipes for the AppImages (x86-64 and 64-bit ARM) and the Android APK. They
  read the emulator's `app.cmake`, so every emulator's builds are made the same way.
- `gfx/`: gfx, what the renderers and the app draw with (`gfx.h`): one C interface over the GPU's API,
  as Ryubing's renderers sit on its GAL. Vulkan's backend is `gfx/vk`: devices of its own or a libretro
  frontend's (`gfx-vulkan.h`), memory from AMD's Vulkan Memory Allocator, and pipelines made once for
  each state, fewer where the GPU has extended dynamic state. GL's is `gfx/gl` (`gfx-gl.h`): GLES 3.0 or
  GL 3.3 core and up, on a context its caller made, running the same shaders as GLSL. Made by
  `arqulators_gfx()` (`cmake/gfx.cmake`); `tests/gfx` draws with it on the machine's Vulkan and GL, and
  `gfx-alloc-bench` there times VMA against allocations of gfx's own on the device it runs on.
- `cmake/vulkan.cmake`: what a Vulkan renderer builds with. `arqulators-vulkan` has Vulkan's headers
  (`deps/vulkan`) and libretro's Vulkan interface (`libretro/vulkan/libretro_vulkan.h`).
  `arqulators_spirv()` (`cmake/spirv.cmake`) compiles shaders to SPIR-V as the core builds, by
  `tools/spirv`, into headers the renderer includes, with each shader's GLSL for gfx's GL backend beside
  it (by SPIRV-Cross). `arqulators_glslang()` (`cmake/glslang.cmake`)
  makes `arqulators-glslang`, glslang for a core that compiles shaders as it runs.
- `deps/`: libretro-common, the LZMA SDK's decoder and rcheevos, as RetroArch carries them (see its README),
  zlib 1.3.2 (`deps/zlib`, built static with `ARQULATORS_STATIC_ZLIB` for builds without a system zlib),
  libchdr (`deps/libchdr`, with its zstd, LZMA and miniz) for CHDs, LZ4 (`deps/lz4`) for compressed RAM,
  stb_vorbis and dr_mp3 (`deps/audio`) for compressed audio tracks, glslang 16.5.0 (`deps/glslang`, its
  README), Vulkan's headers 1.4.359 (`deps/vulkan`), AMD's Vulkan Memory Allocator 3.5.0 (`deps/vma`) and
  SPIRV-Cross's GLSL backend (`deps/SPIRV-Cross`, a build tool's only).
- `tests/`: Arqulators' own tests, built when it's built by itself (`cmake -B build`, then `ctest`
  in `build`).

An emulator takes it as a submodule and adds it with `add_subdirectory`:

```cmake
add_subdirectory(arqulators)
target_link_libraries(cpu PRIVATE arqulators-emit arqulators-common)
target_link_libraries(core_libretro PRIVATE arqulators-libretro)
target_link_options(core_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT})
```

Its other libraries (`arqulators-gb`, `arqulators-disc`, `arqulators-archive`, zlib's `ZLIB::ZLIB`,
libchdr's `chdr-static`) are built only for an emulator that links them. An emulator links `ZLIB::ZLIB`
for zlib, not `z`: the system's zlib, or with `-DARQULATORS_STATIC_ZLIB=ON` the one in `deps/zlib`, built
static.

The app is added from the emulator's own CMakeLists.txt, with its core's sources and its hooks:

```cmake
option(EMU_APP "Build the standalone app" OFF)
if(EMU_APP)
	arqulators_app(emu-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES ${LIBRETRO_SOURCES} app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro LIBS emu)
endif()
```

A GL core's frames stay on the GPU when the SDL renderer supports shared GL textures (under gfx's
drivers, gfx draws them itself). A Vulkan core's frames on SDL's renderer are read back to the CPU;
large uncached downloads use two slots. Screenshots and state thumbnails download on demand, and
recording uses immediate downloads to preserve frame order. RetroArch uses its existing interface.

For reproducible timing, `--benchmark FRAMES CSV game` runs every frame without pacing and
writes run/presentation times and image dimensions. `--benchmark-paced` keeps normal pacing.

Its AppImages are built from the emulator's folder with `arqulators/package/appimage/build.sh`, then
`package.sh` beside it, and its APK with `arqulators/package/android/build.sh`.

A Vulkan renderer takes `cmake/vulkan.cmake`, which needs nothing else of Arqulators (so not zlib):

```cmake
include(arqulators/cmake/vulkan.cmake)
target_link_libraries(renderer PRIVATE arqulators-vulkan)
arqulators_spirv(renderer shaders/blit.vert shaders/blit.frag)    # #include "blit.frag.h"
# and for shaders compiled as the core runs:
enable_language(CXX)
arqulators_glslang()
target_link_libraries(renderer PRIVATE arqulators-glslang)
```

`arqulators-spirv` is built for the machine building: in the same build when it's for that machine and
has C++, otherwise as a build of its own with the machine's compilers (`tools/spirv`), or not at all
when `ARQULATORS_SPIRV_TOOL` names one.

Licensed under the GNU General Public License, version 2 or (at your option) any later version (`LICENSE`),
with the parts of `gb/` that follow SameBoy under its Expat license too (`LICENSES/SameBoy.txt`), except
`libretro/libretro.h` and `libretro/vulkan/libretro_vulkan.h` (MIT, their own headers), `app/stb_truetype.h`
(public domain or MIT), `app/gfx/sgsr.frag` (BSD-3-Clause, from Qualcomm's Snapdragon Game Super Resolution:
`LICENSES/BSD-3-Clause-SGSR.txt`), the fonts in `app/fonts/` (SIL Open Font License 1.1,
`LICENSES/OFL-1.1.txt`) and `deps/`: glslang under the licenses in `deps/glslang`, the Vulkan headers in
`deps/vulkan` and SPIRV-Cross in `deps/SPIRV-Cross` Apache-2.0 OR MIT (SPIRV-Cross's Khronos headers under
their own, in `deps/SPIRV-Cross/LICENSES`), libchdr BSD-3-Clause (`deps/libchdr/LICENSE.txt`, its zstd BSD and
its LZMA and miniz public domain and MIT), LZ4 BSD-2-Clause (`deps/lz4/LICENSE`), zlib under the zlib license
(`deps/zlib/LICENSE`), and the rest MIT and public domain, as each file states.
