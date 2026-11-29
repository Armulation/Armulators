# Builds armulators-spirv by itself for the build machine. cmake/spirv.cmake uses this when the build
# it's part of targets another machine (Android, a toolchain file) or has no C++.
cmake_minimum_required(VERSION 3.13)
project(armulators-spirv C CXX)

if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/glslang.cmake)
armulators_glslang()
add_executable(armulators-spirv spirv.c)
target_link_libraries(armulators-spirv armulators-glslang)
set_target_properties(armulators-spirv PROPERTIES C_STANDARD 11 LINKER_LANGUAGE CXX)
