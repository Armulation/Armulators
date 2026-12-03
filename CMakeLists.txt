cmake_minimum_required(VERSION 3.13)
project(magulators C)

# Code generators: header-only, included as "a64/emit.h", "x64/emit.h" or "a32/emit.h".
add_library(magulators-emit INTERFACE)
target_include_directories(magulators-emit INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/emit)

# Pieces a libretro core shares: options, soft patches, worker threads and stick calibration.
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
add_library(magulators-libretro STATIC libretro/options.c libretro/patch.c libretro/workers.c libretro/stick.c)
target_include_directories(magulators-libretro PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/libretro)
target_link_libraries(magulators-libretro PUBLIC ZLIB::ZLIB Threads::Threads m)
set_target_properties(magulators-libretro PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
# The version script that keeps a core's exports to retro_*.
get_directory_property(MAGULATORS_PARENT PARENT_DIRECTORY)
if(MAGULATORS_PARENT)
	set(MAGULATORS_LINK_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/libretro/link.T PARENT_SCOPE)
endif()

# The standalone app, for an emulator to build with magulators_app() (app/app.cmake).
include(app/app.cmake)
