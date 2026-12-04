cmake_minimum_required(VERSION 3.13)
project(arqulators C)

# Code generators: header-only, included as "a64/emit.h", "x64/emit.h" or "a32/emit.h".
add_library(arqulators-emit INTERFACE)
target_include_directories(arqulators-emit INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/emit)

# Small header-only pieces any part of an emulator may use: the CRC-32 (common/crc32.h), SHA-256
# (common/sha256.h) and MD5 (common/md5.h).
add_library(arqulators-common INTERFACE)
target_include_directories(arqulators-common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/common)

# The ARM CPU (cpu/arm): include files an emulator builds into its own sources with its bus defined.
add_library(arqulators-arm INTERFACE)
target_include_directories(arqulators-arm INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/cpu/arm)

# zlib, as ZLIB::ZLIB for Arqulators' libretro pieces, its archive reading and the emulators: the
# system's, or with ARQULATORS_STATIC_ZLIB zlib 1.3.2 from deps/zlib (unchanged from the release),
# built static, for builds without a sysroot or a system zlib.
option(ARQULATORS_STATIC_ZLIB "Build zlib from deps/zlib, static, instead of using the system's" OFF)
if(NOT TARGET ZLIB::ZLIB)
	if(ARQULATORS_STATIC_ZLIB)
		add_library(arqulators-zlib STATIC EXCLUDE_FROM_ALL deps/zlib/adler32.c deps/zlib/compress.c deps/zlib/crc32.c
			deps/zlib/deflate.c deps/zlib/gzclose.c deps/zlib/gzlib.c deps/zlib/gzread.c deps/zlib/gzwrite.c
			deps/zlib/infback.c deps/zlib/inffast.c deps/zlib/inflate.c deps/zlib/inftrees.c deps/zlib/trees.c
			deps/zlib/uncompr.c deps/zlib/zutil.c)
		target_include_directories(arqulators-zlib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/deps/zlib)
		# What zlib's own build writes into zconf.h; public, as it decides z_off_t for every user too.
		include(CheckIncludeFile)
		check_include_file(unistd.h ARQULATORS_HAVE_UNISTD_H)
		check_include_file(stdarg.h ARQULATORS_HAVE_STDARG_H)
		target_compile_definitions(arqulators-zlib PUBLIC $<$<BOOL:${ARQULATORS_HAVE_UNISTD_H}>:HAVE_UNISTD_H=1>
			$<$<BOOL:${ARQULATORS_HAVE_STDARG_H}>:HAVE_STDARG_H=1>)
		target_compile_options(arqulators-zlib PRIVATE -w -O2)
		set_target_properties(arqulators-zlib PROPERTIES POSITION_INDEPENDENT_CODE ON)
		add_library(ZLIB::ZLIB ALIAS arqulators-zlib)
	else()
		find_package(ZLIB REQUIRED)
		set_target_properties(ZLIB::ZLIB PROPERTIES IMPORTED_GLOBAL TRUE)  # (seen by the emulator too)
	endif()
endif()

# Pieces a libretro core shares: options, soft patches, worker threads, stick calibration, reading
# files and reporting a game that didn't load (files), the NTSC and PAL composite filter, and copying
# what the emulators' old arm names left to the new ones (migrate).
find_package(Threads REQUIRED)
add_library(arqulators-libretro STATIC libretro/options.c libretro/patch.c libretro/workers.c libretro/stick.c
	libretro/files.c libretro/composite.c libretro/migrate.c)
target_include_directories(arqulators-libretro PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/libretro)
target_link_libraries(arqulators-libretro PUBLIC arqulators-common ZLIB::ZLIB Threads::Threads m)
set_target_properties(arqulators-libretro PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
# The version script that keeps a core's exports to retro_*.
get_directory_property(ARQULATORS_PARENT PARENT_DIRECTORY)
if(ARQULATORS_PARENT)
	set(ARQULATORS_LINK_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/libretro/link.T PARENT_SCOPE)
endif()

# RetroArch's archive reading (deps/libretro-common and the LZMA SDK's 7z decoder in deps/7zip), for
# games in a .zip or .7z. The app uses it too.
if(NOT TARGET arqulators-archive)
	file(GLOB_RECURSE ARQULATORS_ARCHIVE_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/deps/libretro-common/*.c
		${CMAKE_CURRENT_SOURCE_DIR}/deps/7zip/*.c)
	add_library(arqulators-archive STATIC EXCLUDE_FROM_ALL ${ARQULATORS_ARCHIVE_SOURCES})
	target_include_directories(arqulators-archive PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/deps/libretro-common/include
		PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/deps)
	target_compile_definitions(arqulators-archive PRIVATE HAVE_ZLIB HAVE_7ZIP)
	target_compile_options(arqulators-archive PRIVATE -w -O2)
	set_target_properties(arqulators-archive PROPERTIES POSITION_INDEPENDENT_CODE ON)
	target_link_libraries(arqulators-archive PUBLIC ZLIB::ZLIB)
endif()

# libchdr (deps/libchdr, with its zstd, LZMA and miniz), for CHD discs: chdr-static, and miniz. An
# emulator sets libchdr's options (MINIZ_DEFLATE_APIS and so on) before it adds Arqulators.
if(NOT TARGET chdr-static)
	# (miniz's zip reading for archives, and its deflate for arqPSX's PNGs)
	set(MINIZ_DEFLATE_APIS ON CACHE BOOL "" FORCE)
	set(MINIZ_ARCHIVE_APIS ON CACHE BOOL "" FORCE)
	add_subdirectory(deps/libchdr EXCLUDE_FROM_ALL)
endif()

# A .zip's members read where they are (disc/inplace.h): the discs in archives below, and the other files
# a game brings in its zip (arqSNES's MSU-1 tracks).
add_library(arqulators-zip STATIC EXCLUDE_FROM_ALL disc/inplace.c)
target_include_directories(arqulators-zip PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/disc
	PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/deps/libchdr/deps/miniz-3.1.1)
target_link_libraries(arqulators-zip PUBLIC miniz Threads::Threads)
target_compile_options(arqulators-zip PRIVATE -O2)
set_target_properties(arqulators-zip PROPERTIES POSITION_INDEPENDENT_CODE ON)

# A cue sheet's compressed audio tracks (disc/discaudio.h): Ogg Vorbis (stb_vorbis) and MP3 (dr_mp3) from
# deps/audio, FLAC with libchdr's dr_flac, decoded as they're read.
add_library(arqulators-discaudio STATIC EXCLUDE_FROM_ALL disc/discaudio.c deps/audio/decoders.c)
target_include_directories(arqulators-discaudio PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/disc)
target_link_libraries(arqulators-discaudio PUBLIC chdr-static m)
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/deps/audio/decoders.c PROPERTIES COMPILE_OPTIONS -w)
target_compile_options(arqulators-discaudio PRIVATE -O2)
set_target_properties(arqulators-discaudio PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Compact discs (disc/): the images arqPSX and arqSAT read, their tables of contents and subchannel
# (disc.h), and discs in a .zip or .7z read in place or unpacked (archive.h).
add_library(arqulators-disc STATIC EXCLUDE_FROM_ALL disc/disc.c disc/archive.c disc/unpack.c deps/lz4/lz4.c)
target_include_directories(arqulators-disc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/disc
	PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/deps/libchdr/deps/miniz-3.1.1 ${CMAKE_CURRENT_SOURCE_DIR}/deps/lz4
	${CMAKE_CURRENT_SOURCE_DIR}/deps/7zip)
target_link_libraries(arqulators-disc PUBLIC arqulators-zip arqulators-discaudio chdr-static miniz arqulators-archive Threads::Threads m)
target_compile_options(arqulators-disc PRIVATE -O2)
set_target_properties(arqulators-disc PROPERTIES POSITION_INDEPENDENT_CODE ON)

# arqGB, the Game Boy and Game Boy Color: arqGBA's, and the Super Game Boy's in arqSNES.
file(GLOB ARQULATORS_GB_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/gb/*.c)
add_library(arqulators-gb STATIC EXCLUDE_FROM_ALL ${ARQULATORS_GB_SOURCES})
target_include_directories(arqulators-gb PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/gb)
target_link_libraries(arqulators-gb PRIVATE arqulators-common)
target_compile_options(arqulators-gb PRIVATE -O3)
set_target_properties(arqulators-gb PROPERTIES POSITION_INDEPENDENT_CODE ON)
include(CheckIPOSupported)
check_ipo_supported(RESULT ARQULATORS_IPO OUTPUT ARQULATORS_IPO_WHY LANGUAGES C)
if(ARQULATORS_IPO)
	set_property(TARGET arqulators-gb PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# retrorun and lrshot (tools/), which run any libretro core headless for an emulator's checks and
# comparisons, built beside its own programs (in its build folder) when it asks for them with
# ARQULATORS_TOOLS.
add_executable(retrorun EXCLUDE_FROM_ALL tools/retrorun.c)
add_executable(lrshot EXCLUDE_FROM_ALL tools/lrshot.c)
foreach(tool retrorun lrshot)
	target_include_directories(${tool} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libretro)
	target_link_libraries(${tool} PRIVATE ${CMAKE_DL_LIBS} m)
	target_compile_options(${tool} PRIVATE -Wno-unused-parameter)
	set_target_properties(${tool} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endforeach()
if(ARQULATORS_TOOLS OR NOT ARQULATORS_PARENT)
	add_custom_target(arqulators-tools ALL DEPENDS retrorun lrshot)
endif()

# Vulkan for renderers: arqulators-vulkan carries Vulkan's and libretro's headers, and glslang compiles
# the shaders through arqulators_spirv() or arqulators_glslang() (cmake/vulkan.cmake). Also gfx, the
# graphics layer the renderers and the app draw with, built by arqulators_gfx() (cmake/gfx.cmake).
include(cmake/gfx.cmake)

# The standalone app, for an emulator to build with arqulators_app() (app/app.cmake).
include(app/app.cmake)

# Arqulators' own tests, built only when Arqulators is built by itself. Run them with ctest after the build.
if(NOT ARQULATORS_PARENT)
	enable_testing()
	add_subdirectory(tests)
endif()
