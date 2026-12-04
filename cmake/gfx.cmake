# gfx (gfx/gfx.h) is Arqulators' graphics layer: one C interface over Vulkan (gfx/vk) and GL (gfx/gl),
# used by the renderers and the app.
#
#   arqulators_gfx()
#
# creates arqulators-gfx, a static library, once. It needs C++ for AMD's Vulkan Memory Allocator
# (deps/vma), so call it after enable_language(CXX). The library is only built when a target links it.
# Vulkan is loaded at run time (libvulkan, or the libretro frontend's) and GL comes from the caller's
# context, so neither is linked.

include(${CMAKE_CURRENT_LIST_DIR}/vulkan.cmake)
set(ARQULATORS_GFX_DIR ${CMAKE_CURRENT_LIST_DIR}/.. CACHE INTERNAL "")

function(arqulators_gfx)
	if(TARGET arqulators-gfx)
		return()
	endif()
	set(root ${ARQULATORS_GFX_DIR})
	find_package(Threads REQUIRED)
	add_library(arqulators-gfx STATIC ${root}/gfx/gfx.c ${root}/gfx/vk/device.c ${root}/gfx/vk/memory.c ${root}/gfx/vk/pipeline.c
		${root}/gfx/vk/commands.c ${root}/gfx/vk/present.c ${root}/gfx/vk/frontend.c ${root}/gfx/vk/vma.cpp
		${root}/gfx/gl/device.c ${root}/gfx/gl/resources.c ${root}/gfx/gl/commands.c ${root}/gfx/gl/egl.c ${root}/gfx/host.c)
	# libretro_vulkan.h includes libretro.h: gfx itself gets Arqulators' copy, and a core gets its own.
	target_include_directories(arqulators-gfx PUBLIC ${root}/gfx PRIVATE ${root}/deps/vma ${root}/libretro)
	target_link_libraries(arqulators-gfx PUBLIC arqulators-vulkan Threads::Threads ${CMAKE_DL_LIBS})
	# Vulkan's functions are loaded for each device (gfx/vk/vk.h).
	target_compile_definitions(arqulators-gfx PUBLIC VK_NO_PROTOTYPES)
	set_target_properties(arqulators-gfx PROPERTIES C_STANDARD 11 CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
		POSITION_INDEPENDENT_CODE ON EXCLUDE_FROM_ALL ON)
	target_compile_options(arqulators-gfx PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-parameter>)
	set_source_files_properties(${root}/gfx/vk/vma.cpp PROPERTIES COMPILE_OPTIONS -w)
endfunction()
