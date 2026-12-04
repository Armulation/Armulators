# glslang (Khronos) compiles the renderers' shaders. Only its GLSL front end and SPIR-V back end are
# built, from the sources in ARQULATORS_GLSLANG_DIR (16.5.0, deps/glslang), and without glslang's own
# CMake files, because they ask for a newer CMake than our builds have.
#
#   arqulators_glslang()
#
# creates arqulators-glslang, a static library with glslang's C interface (glslang_c_interface.h), once.
# It's for cores that compile shaders at run time and for arqulators-spirv. It needs C++, so call it
# after enable_language(CXX). The library is only built when a target links it.

set(ARQULATORS_GLSLANG_DIR "${CMAKE_CURRENT_LIST_DIR}/../deps/glslang" CACHE PATH "glslang's source")

function(arqulators_glslang)
	if(TARGET arqulators-glslang)
		return()
	endif()
	set(GLSLANG ${ARQULATORS_GLSLANG_DIR})
	if(NOT EXISTS ${GLSLANG}/glslang/MachineIndependent/ShaderLang.cpp)
		message(FATAL_ERROR "glslang's source isn't in ${GLSLANG} (ARQULATORS_GLSLANG_DIR)")
	endif()
	set(info ${CMAKE_BINARY_DIR}/arqulators-glslang-info)
	file(WRITE ${info}/glslang/build_info.h
		"#ifndef GLSLANG_BUILD_INFO\n#define GLSLANG_BUILD_INFO\n"
		"#define GLSLANG_VERSION_MAJOR 16\n#define GLSLANG_VERSION_MINOR 5\n#define GLSLANG_VERSION_PATCH 0\n#define GLSLANG_VERSION_FLAVOR \"\"\n"
		"#define GLSLANG_VERSION_GREATER_THAN(major, minor, patch) ((GLSLANG_VERSION_MAJOR) > (major) || ((major) == GLSLANG_VERSION_MAJOR && ((GLSLANG_VERSION_MINOR) > (minor) || ((minor) == GLSLANG_VERSION_MINOR && (GLSLANG_VERSION_PATCH) > (patch)))))\n"
		"#define GLSLANG_VERSION_GREATER_OR_EQUAL_TO(major, minor, patch) ((GLSLANG_VERSION_MAJOR) > (major) || ((major) == GLSLANG_VERSION_MAJOR && ((GLSLANG_VERSION_MINOR) > (minor) || ((minor) == GLSLANG_VERSION_MINOR && (GLSLANG_VERSION_PATCH >= (patch))))))\n"
		"#define GLSLANG_VERSION_LESS_THAN(major, minor, patch) ((GLSLANG_VERSION_MAJOR) < (major) || ((major) == GLSLANG_VERSION_MAJOR && ((GLSLANG_VERSION_MINOR) < (minor) || ((minor) == GLSLANG_VERSION_MINOR && (GLSLANG_VERSION_PATCH) < (patch)))))\n"
		"#define GLSLANG_VERSION_LESS_OR_EQUAL_TO(major, minor, patch) ((GLSLANG_VERSION_MAJOR) < (major) || ((major) == GLSLANG_VERSION_MAJOR && ((GLSLANG_VERSION_MINOR) < (minor) || ((minor) == GLSLANG_VERSION_MINOR && (GLSLANG_VERSION_PATCH <= (patch))))))\n"
		"#endif\n")
	set(sources
		glslang/CInterface/glslang_c_interface.cpp
		glslang/GenericCodeGen/CodeGen.cpp glslang/GenericCodeGen/Link.cpp
		glslang/MachineIndependent/glslang_tab.cpp glslang/MachineIndependent/attribute.cpp glslang/MachineIndependent/Constant.cpp
		glslang/MachineIndependent/iomapper.cpp glslang/MachineIndependent/InfoSink.cpp glslang/MachineIndependent/Initialize.cpp
		glslang/MachineIndependent/IntermTraverse.cpp glslang/MachineIndependent/Intermediate.cpp glslang/MachineIndependent/ParseContextBase.cpp
		glslang/MachineIndependent/ParseHelper.cpp glslang/MachineIndependent/PoolAlloc.cpp glslang/MachineIndependent/RemoveTree.cpp
		glslang/MachineIndependent/Scan.cpp glslang/MachineIndependent/ShaderLang.cpp glslang/MachineIndependent/SpirvIntrinsics.cpp
		glslang/MachineIndependent/SymbolTable.cpp glslang/MachineIndependent/Versions.cpp glslang/MachineIndependent/intermOut.cpp
		glslang/MachineIndependent/limits.cpp glslang/MachineIndependent/linkValidate.cpp glslang/MachineIndependent/parseConst.cpp
		glslang/MachineIndependent/reflection.cpp glslang/MachineIndependent/preprocessor/Pp.cpp glslang/MachineIndependent/preprocessor/PpAtom.cpp
		glslang/MachineIndependent/preprocessor/PpContext.cpp glslang/MachineIndependent/preprocessor/PpScanner.cpp
		glslang/MachineIndependent/preprocessor/PpTokens.cpp glslang/MachineIndependent/propagateNoContraction.cpp
		glslang/OSDependent/Unix/ossource.cpp
		glslang/ResourceLimits/ResourceLimits.cpp glslang/ResourceLimits/resource_limits_c.cpp
		SPIRV/GlslangToSpv.cpp SPIRV/InReadableOrder.cpp SPIRV/Logger.cpp SPIRV/SpvBuilder.cpp SPIRV/SpvPostProcess.cpp SPIRV/doc.cpp
		SPIRV/SpvTools.cpp SPIRV/disassemble.cpp SPIRV/CInterface/spirv_c_interface.cpp)
	list(TRANSFORM sources PREPEND ${GLSLANG}/)
	find_package(Threads REQUIRED)
	add_library(arqulators-glslang STATIC ${sources})
	set_target_properties(arqulators-glslang PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
		CXX_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON EXCLUDE_FROM_ALL ON)
	target_include_directories(arqulators-glslang PUBLIC ${GLSLANG} ${info})
	target_compile_definitions(arqulators-glslang PUBLIC ENABLE_SPIRV GLSLANG_OSINCLUDE_UNIX ENABLE_OPT=0)
	target_compile_options(arqulators-glslang PRIVATE -w)
	target_link_libraries(arqulators-glslang PUBLIC Threads::Threads)
endfunction()
