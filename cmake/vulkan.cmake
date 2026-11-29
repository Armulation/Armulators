# Vulkan for a renderer. armulators-vulkan provides Vulkan's headers (deps/vulkan) and libretro's Vulkan
# interface (libretro/vulkan/libretro_vulkan.h, which includes the core's own libretro.h). glslang
# compiles the shaders: armulators_spirv() (spirv.cmake) does it while the core builds, and
# armulators_glslang() (glslang.cmake) builds the library that compiles them at run time.
#
# Armulators' CMakeLists.txt includes this file. A core that needs only this and not the rest of
# Armulators (whose libretro pieces need zlib) can include it from the submodule with
# include(armulators/cmake/vulkan.cmake).

if(NOT TARGET armulators-vulkan)
	add_library(armulators-vulkan INTERFACE)
	target_include_directories(armulators-vulkan INTERFACE ${CMAKE_CURRENT_LIST_DIR}/../deps/vulkan/include
		${CMAKE_CURRENT_LIST_DIR}/../libretro/vulkan)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/spirv.cmake)
