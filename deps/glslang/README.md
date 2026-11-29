glslang 16.5.0 (github.com/KhronosGroup/glslang): the parts Armulators builds (`cmake/glslang.cmake`),
the GLSL front end and the SPIR-V back end (and `StandAlone/DirStackFileIncluder.h`, which its C interface includes). Licenses in `LICENSE.txt` and `LICENSES/`. `SPIRV/hex_float.h`
is armN64's (GPL-2.0-or-later) in place of SPIRV-Tools' Apache-2.0 `hex_float.h` and `bitutils.h`:
it rounds a 16- or 8-bit float constant toward zero, where SPIRV-Tools rounds to nearest, so the
renderers' shaders make none.
