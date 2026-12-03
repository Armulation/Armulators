# Tests for gfx, run on whatever Vulkan the machine has. That's Mesa's lavapipe if there's no GPU.
enable_language(CXX)
armulators_gfx()
add_executable(gfx-test gfx-test.c)
set_target_properties(gfx-test PROPERTIES C_STANDARD 11)
target_compile_options(gfx-test PRIVATE -Wall -Wextra)
target_include_directories(gfx-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../libretro)
target_link_libraries(gfx-test armulators-gfx ${CMAKE_DL_LIBS})
armulators_spirv(gfx-test shaders/color.vert shaders/color.frag shaders/screen.vert shaders/textured.frag shaders/fill.comp
	shaders/fetch.frag shaders/half.comp shaders/wide.comp shaders/gather.frag shaders/coord.frag shaders/pairs.frag
	shaders/depth.vert shaders/empty.frag shaders/points.comp shaders/points.vert shaders/points.frag)
# points.frag a second time as fetch_points.frag.h, reading the pixel it draws over
armulators_spirv(gfx-test shaders/points.frag DEFINES FETCH PREFIX fetch_)
# Built for Vulkan 1.1 because its SPIR-V puts 8- and 16-bit storage in storage buffers, which
# storageBuffer8BitAccess and storageBuffer16BitAccess cover. Vulkan 1.0's SPIR-V puts them in the Uniform
# class, which needs more.
armulators_spirv(gfx-test shaders/small.comp VULKAN 1.1)
add_test(NAME gfx COMMAND gfx-test)
# Test the GL backend too where there's EGL. That's Mesa's, with no window, and llvmpipe if there's no GPU.
find_path(EGL_INCLUDE_DIR EGL/egl.h)
find_library(EGL_LIBRARY EGL)
if(EGL_INCLUDE_DIR AND EGL_LIBRARY)
	target_compile_definitions(gfx-test PRIVATE GFX_TEST_GL)
	target_include_directories(gfx-test PRIVATE ${EGL_INCLUDE_DIR})
	target_link_libraries(gfx-test ${EGL_LIBRARY})
endif()

# gfx-alloc-bench (alloc-bench.c) compares VMA with gfx's own allocations. It's meant to be run on the target
# device. ctest runs a short version so it keeps working.
add_executable(gfx-alloc-bench alloc-bench.c)
set_target_properties(gfx-alloc-bench PROPERTIES C_STANDARD 11)
target_compile_options(gfx-alloc-bench PRIVATE -Wall -Wextra)
target_include_directories(gfx-alloc-bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../deps/vma)
target_link_libraries(gfx-alloc-bench armulators-gfx ${CMAKE_DL_LIBS})
add_test(NAME gfx-alloc-bench COMMAND gfx-alloc-bench --quick)
