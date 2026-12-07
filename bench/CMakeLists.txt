# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# The benchmark's helper programs. None is part of the
# format's tooling. They are built only when their libraries are found, and
# nothing else depends on them.
#
# libfdk-aac is not vendored and Homebrew no longer carries it. Build it
# from source and point LFAC_FDK_PREFIX at where it was installed: see
# bench/README.md.
set(LFAC_FDK_PREFIX "${PROJECT_SOURCE_DIR}/build/bench-deps/prefix" CACHE PATH
    "Where libfdk-aac was installed")
find_path(OGG_INCLUDE ogg/ogg.h)
find_library(OGG_LIB ogg)
find_path(FDK_INCLUDE fdk-aac/aacenc_lib.h HINTS ${LFAC_FDK_PREFIX}/include)
find_library(FDK_LIB fdk-aac HINTS ${LFAC_FDK_PREFIX}/lib)

if(TARGET lfacenc)
  add_executable(bench_condition bench_condition.c)
  target_include_directories(bench_condition SYSTEM PRIVATE
    ${SNDFILE_INCLUDE} ${SOXR_INCLUDE} ${EBUR128_INCLUDE})
  target_link_libraries(bench_condition PRIVATE ${SNDFILE_LIB} ${SOXR_LIB} ${EBUR128_LIB} m)
  lfac_target_defaults(bench_condition)
endif()

if(OGG_INCLUDE AND OGG_LIB)
  add_executable(bench_oggmux bench_oggmux.c)
  target_include_directories(bench_oggmux SYSTEM PRIVATE ${OGG_INCLUDE})
  target_link_libraries(bench_oggmux PRIVATE ${OGG_LIB})
  lfac_target_defaults(bench_oggmux)
endif()

if(FDK_INCLUDE AND FDK_LIB AND TARGET lfacenc)
  add_executable(bench_aac bench_aac.c)
  target_include_directories(bench_aac SYSTEM PRIVATE ${FDK_INCLUDE} ${SNDFILE_INCLUDE})
  target_link_libraries(bench_aac PRIVATE ${FDK_LIB} ${SNDFILE_LIB} m)
  # libfdk-aac is C++ inside.
  set_target_properties(bench_aac PROPERTIES LINKER_LANGUAGE C)
  target_link_libraries(bench_aac PRIVATE c++)
  lfac_target_defaults(bench_aac)
else()
  message(STATUS "libfdk-aac was not found: bench_aac is not built and the "
                 "benchmark skips AAC.")
endif()
