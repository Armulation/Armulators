# Builds arqulators-spirv by itself for the build machine. cmake/spirv.cmake uses this when the build
# it's part of targets another machine (Android, a toolchain file) or has no C++.
cmake_minimum_required(VERSION 3.13)
project(arqulators-spirv C CXX)

if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/spirv.cmake)
arqulators_glslang()
arqulators_spirv_sources(sources)
add_executable(arqulators-spirv ${sources})
target_include_directories(arqulators-spirv PRIVATE ${ARQULATORS_SPIRV_CROSS_DIR})
target_link_libraries(arqulators-spirv arqulators-glslang)
set_target_properties(arqulators-spirv PROPERTIES C_STANDARD 11 CXX_STANDARD 11 LINKER_LANGUAGE CXX)
