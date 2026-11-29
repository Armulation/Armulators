# SPIRV-Cross

SPIRV-Cross (github.com/KhronosGroup/SPIRV-Cross), tag `vulkan-sdk-1.4.363.0`: its parser and GLSL
backend, which `tools/spirv` uses as the build runs to turn each shader's SPIR-V into the GLSL that
gfx's GL backend compiles. It's a build tool only: nothing of it goes into the cores or the app.

These files are unchanged from the tag's source archive (SHA-256
`f708982e88b763ef5b0394ed468fc2c3628f68cdab89f2e7a946cd628c04e721`); the rest of the repository (the
other backends, the command line tool, the tests) is left out.

The sources are Apache-2.0 OR MIT (`LICENSE`, `LICENSES/`); `spirv.hpp`, `GLSL.std.450.h` and
`NonSemanticShaderDebugInfo100.h` are the Khronos Group's, under the license in their headers
(`LICENSES/LicenseRef-KhronosFreeUse.txt`).
