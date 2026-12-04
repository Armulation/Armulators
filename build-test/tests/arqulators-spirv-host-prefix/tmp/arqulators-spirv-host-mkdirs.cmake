# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file Copyright.txt or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION 3.5)

file(MAKE_DIRECTORY
  "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/cmake/../tools/spirv"
  "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/arqulators-spirv-host"
  "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/tests/arqulators-spirv-host-prefix"
  "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/tests/arqulators-spirv-host-prefix/tmp"
  "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/tests/arqulators-spirv-host-prefix/src/arqulators-spirv-host-stamp"
  "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/tests/arqulators-spirv-host-prefix/src"
  "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/tests/arqulators-spirv-host-prefix/src/arqulators-spirv-host-stamp"
)

set(configSubDirs )
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/tests/arqulators-spirv-host-prefix/src/arqulators-spirv-host-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "/tmp/claude-1000/-home-jake-retroforge/de512e10-1b44-4151-9249-cbf2b2edfb27/scratchpad/arq/Armulators/build-test/tests/arqulators-spirv-host-prefix/src/arqulators-spirv-host-stamp${cfgdir}") # cfgdir has leading slash
endif()
