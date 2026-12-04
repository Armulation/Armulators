# arqulators_spirv() compiles the shaders as spirv-test builds, and spirv-test checks their SPIR-V
# when it runs.
add_executable(spirv-test spirv/spirv-test.c)
set_target_properties(spirv-test PROPERTIES C_STANDARD 11)
target_compile_options(spirv-test PRIVATE -Wall -Wextra)
arqulators_spirv(spirv-test spirv/blit.vert spirv/blit.frag)
arqulators_spirv(spirv-test spirv/fill.comp DEFINES WIDTH=8 HEIGHT=4)
arqulators_spirv(spirv-test spirv/fill.comp PREFIX wide_ DEFINES WIDTH=64 HEIGHT=1 VULKAN 1.1)
add_test(NAME spirv COMMAND spirv-test)

# A shader that doesn't compile. arqulators-spirv has to name its file and line, even after a -D.
arqulators_spirv_tool(tool toolDepends)
add_test(NAME spirv-error COMMAND ${tool} -D UNUSED=1 ${CMAKE_CURRENT_SOURCE_DIR}/spirv/broken.frag
	${CMAKE_CURRENT_BINARY_DIR}/broken.frag.h broken_frag)
set_tests_properties(spirv-error PROPERTIES PASS_REGULAR_EXPRESSION "broken\\.frag:6: error: 'undeclared' : undeclared identifier")
# The same for an include it can't find.
add_test(NAME spirv-missing-include COMMAND ${tool} ${CMAKE_CURRENT_SOURCE_DIR}/spirv/missing.frag
	${CMAKE_CURRENT_BINARY_DIR}/missing.frag.h missing_frag)
set_tests_properties(spirv-missing-include PROPERTIES PASS_REGULAR_EXPRESSION "missing\\.frag:3: error:.*nowhere\\.glsl")

# The gfx tests run on the machine's Vulkan. They have their own folder because it enables C++. The tests
# above build without C++, so arqulators-spirv is built on its own for them, while this folder builds it
# as part of the main build.
add_subdirectory(gfx)
