# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# The fuzz targets. Each is built twice over, depending on the
# configuration:
#
#   LFAC_FUZZ=OFF (the default)  with standalone.c as the driver. Any
#       compiler will do. The test suite replays seeds through these.
#   LFAC_FUZZ=ON                 with libFuzzer. Needs a clang that ships
#       it. Apple's does not: use an upstream LLVM (see README.md).
set(LFAC_FUZZ_TARGETS header meta nav text_dirs chunk_streams footer)

foreach(name ${LFAC_FUZZ_TARGETS})
  if(LFAC_FUZZ)
    add_executable(fuzz_${name} fuzz_${name}.c)
    target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer)
  else()
    add_executable(fuzz_${name} fuzz_${name}.c standalone.c)
  endif()
  target_link_libraries(fuzz_${name} PRIVATE lfac)
  # The targets reach into src/ for the checksum and load helpers.
  target_include_directories(fuzz_${name} PRIVATE ${PROJECT_SOURCE_DIR}/src)
  lfac_target_defaults(fuzz_${name})
endforeach()
