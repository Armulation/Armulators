# Compiles shaders to SPIR-V while a target builds, using armulators-spirv (tools/spirv/spirv.c) and glslang.
#
#   armulators_spirv(target shader... [DEFINES name[=value]...] [INCLUDES folder...]
#                    [DEPENDS file...] [PREFIX prefix] [VULKAN 1.0|1.1|1.2|1.3])
#
# Each shader (Vulkan GLSL with its own #version: .vert, .frag, .comp, .geom, .tesc or .tese) becomes a
# header that the target's sources include by the shader's name plus .h, with PREFIX in front. For
# blit.frag that's #include "blit.frag.h", which holds static const uint32_t blit_frag[]. Its sizeof is
# the codeSize VkShaderModuleCreateInfo takes. DEFINES are #defines put before each shader, and PREFIX
# tells apart the same shader built more than once with other defines. INCLUDES are folders searched by
# #include besides each shader's own. DEPENDS lists the files the shaders include, so the headers are
# made again when those change. By default that's the .glsl files next to each shader. VULKAN is the
# lowest Vulkan version the SPIR-V is for, 1.0 by default. Call this in the directory that made the target.
#
# armulators-spirv is built for the build machine. It's built inside this build when that targets the
# same machine and has C++, as a separate build (tools/spirv) otherwise, or not at all when
# ARMULATORS_SPIRV_TOOL names one that's already built.

include(${CMAKE_CURRENT_LIST_DIR}/glslang.cmake)
set(ARMULATORS_SPIRV_SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../tools/spirv CACHE INTERNAL "")
# SPIRV-Cross's GLSL backend turns each shader's SPIR-V into GLSL for gfx's GL backend.
set(ARMULATORS_SPIRV_CROSS_DIR ${CMAKE_CURRENT_LIST_DIR}/../deps/SPIRV-Cross CACHE PATH "SPIRV-Cross's source")

# Sets OUT to armulators-spirv's sources: its own, plus SPIRV-Cross's parser and GLSL backend.
function(armulators_spirv_sources OUT)
	set(cross ${ARMULATORS_SPIRV_CROSS_DIR})
	set(${OUT} ${ARMULATORS_SPIRV_SOURCE_DIR}/spirv.c ${ARMULATORS_SPIRV_SOURCE_DIR}/glsl.cpp ${cross}/spirv_cross.cpp
		${cross}/spirv_parser.cpp ${cross}/spirv_cross_parsed_ir.cpp ${cross}/spirv_cfg.cpp ${cross}/spirv_glsl.cpp PARENT_SCOPE)
endfunction()
set(ARMULATORS_SPIRV_TOOL "" CACHE FILEPATH "armulators-spirv built for this machine, used in place of building it")

# Sets COMMAND to the command that runs armulators-spirv, and DEPENDS to what running it has to wait for.
function(armulators_spirv_tool COMMAND DEPENDS)
	if(ARMULATORS_SPIRV_TOOL)
		set(${COMMAND} ${ARMULATORS_SPIRV_TOOL} PARENT_SCOPE)
		set(${DEPENDS} ${ARMULATORS_SPIRV_TOOL} PARENT_SCOPE)
	elseif(NOT CMAKE_CROSSCOMPILING AND CMAKE_CXX_COMPILER_LOADED)
		if(NOT TARGET armulators-spirv)
			armulators_glslang()
			armulators_spirv_sources(sources)
			add_executable(armulators-spirv ${sources})
			target_include_directories(armulators-spirv PRIVATE ${ARMULATORS_SPIRV_CROSS_DIR})
			target_link_libraries(armulators-spirv armulators-glslang)
			set_target_properties(armulators-spirv PROPERTIES C_STANDARD 11 CXX_STANDARD 11 LINKER_LANGUAGE CXX EXCLUDE_FROM_ALL ON)
		endif()
		set(${COMMAND} armulators-spirv PARENT_SCOPE)
		set(${DEPENDS} armulators-spirv PARENT_SCOPE)
	else()
		set(dir ${CMAKE_BINARY_DIR}/armulators-spirv-host)
		set(tool ${dir}/armulators-spirv)
		if(NOT TARGET armulators-spirv-host)
			include(ExternalProject)
			# Configure it with the build machine's own compilers. The toolchain file, and CC, CXX and their
			# flags when they're set, belong to this build, so they're left out.
			ExternalProject_Add(armulators-spirv-host
				SOURCE_DIR ${ARMULATORS_SPIRV_SOURCE_DIR}
				BINARY_DIR ${dir}
				CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS --unset=LDFLAGS
					${CMAKE_COMMAND} -G ${CMAKE_GENERATOR} -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
					-DCMAKE_BUILD_TYPE=Release -DARMULATORS_GLSLANG_DIR=${ARMULATORS_GLSLANG_DIR}
					-DARMULATORS_SPIRV_CROSS_DIR=${ARMULATORS_SPIRV_CROSS_DIR} ${ARMULATORS_SPIRV_SOURCE_DIR}
				BUILD_COMMAND ${CMAKE_COMMAND} --build . --target armulators-spirv
				INSTALL_COMMAND ""
				BUILD_BYPRODUCTS ${tool})
		endif()
		set(${COMMAND} ${tool} PARENT_SCOPE)
		set(${DEPENDS} armulators-spirv-host ${tool} PARENT_SCOPE)
	endif()
endfunction()

function(armulators_spirv TARGET)
	cmake_parse_arguments(ARG "" "PREFIX;VULKAN" "DEFINES;INCLUDES;DEPENDS" ${ARGN})
	armulators_spirv_tool(tool toolDepends)
	set(out ${CMAKE_CURRENT_BINARY_DIR}/${TARGET}-spirv)
	file(MAKE_DIRECTORY ${out})
	set(args)
	foreach(define ${ARG_DEFINES})
		list(APPEND args -D ${define})
	endforeach()
	foreach(folder ${ARG_INCLUDES})
		get_filename_component(folder ${folder} ABSOLUTE)
		list(APPEND args -I ${folder})
	endforeach()
	if(ARG_VULKAN)
		list(APPEND args --vulkan ${ARG_VULKAN})
	endif()
	set(headers)
	foreach(shader ${ARG_UNPARSED_ARGUMENTS})
		get_filename_component(shader ${shader} ABSOLUTE)
		get_filename_component(name ${shader} NAME)
		get_filename_component(folder ${shader} DIRECTORY)
		set(header ${out}/${ARG_PREFIX}${name}.h)
		string(MAKE_C_IDENTIFIER ${ARG_PREFIX}${name} array)
		set(depends ${ARG_DEPENDS})
		if(NOT ARG_DEPENDS)
			file(GLOB depends ${folder}/*.glsl)
		endif()
		add_custom_command(OUTPUT ${header}
			COMMAND ${tool} ${args} ${shader} ${header} ${array}
			DEPENDS ${shader} ${depends} ${toolDepends}
			COMMENT "SPIR-V for ${ARG_PREFIX}${name}"
			VERBATIM)
		list(APPEND headers ${header})
	endforeach()
	target_sources(${TARGET} PRIVATE ${headers})
	target_include_directories(${TARGET} PRIVATE ${out})
endfunction()
