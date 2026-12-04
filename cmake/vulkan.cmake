# Vulkan for a renderer. arqulators-vulkan provides Vulkan's headers (deps/vulkan) and libretro's Vulkan
# interface (libretro/vulkan/libretro_vulkan.h, which includes the core's own libretro.h). glslang
# compiles the shaders: arqulators_spirv() (spirv.cmake) does it while the core builds, and
# arqulators_glslang() (glslang.cmake) builds the library that compiles them at run time.
#
# Arqulators' CMakeLists.txt includes this file. A core that needs only this and not the rest of
# Arqulators (whose libretro pieces need zlib) can include it from the submodule with
# include(arqulators/cmake/vulkan.cmake).

if(NOT TARGET arqulators-vulkan)
	add_library(arqulators-vulkan INTERFACE)
	target_include_directories(arqulators-vulkan INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../deps/vulkan/include
		${CMAKE_CURRENT_LIST_DIR}/../libretro/vulkan)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/spirv.cmake)
