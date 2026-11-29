# Builds armulators-spirv by itself for the build machine. cmake/spirv.cmake uses this when the build
# it's part of targets another machine (Android, a toolchain file) or has no C++.
cmake_minimum_required(VERSION 3.13)
project(armulators-spirv C CXX)

if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/spirv.cmake)
armulators_glslang()
armulators_spirv_sources(sources)
add_executable(armulators-spirv ${sources})
target_include_directories(armulators-spirv PRIVATE ${ARMULATORS_SPIRV_CROSS_DIR})
target_link_libraries(armulators-spirv armulators-glslang)
set_target_properties(armulators-spirv PROPERTIES C_STANDARD 11 CXX_STANDARD 11 LINKER_LANGUAGE CXX)
