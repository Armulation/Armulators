cmake_minimum_required(VERSION 3.13)
project(arqulators C)

# Code generators: header-only, included as "a64/emit.h", "x64/emit.h" or "a32/emit.h".
add_library(arqulators-emit INTERFACE)
target_include_directories(arqulators-emit INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/emit)

# Pieces a libretro core shares: options, soft patches, worker threads and stick calibration.
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
add_library(arqulators-libretro STATIC libretro/options.c libretro/patch.c libretro/workers.c libretro/stick.c)
target_include_directories(arqulators-libretro PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/libretro)
target_link_libraries(arqulators-libretro PUBLIC ZLIB::ZLIB Threads::Threads m)
set_target_properties(arqulators-libretro PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
# The version script that keeps a core's exports to retro_*.
get_directory_property(ARQULATORS_PARENT PARENT_DIRECTORY)
if(ARQULATORS_PARENT)
	set(ARQULATORS_LINK_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/libretro/link.T PARENT_SCOPE)
endif()

# The standalone app, for an emulator to build with arqulators_app() (app/app.cmake).
include(app/app.cmake)
