# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# Vendored third-party code. See README.md for versions,
# sources and checksums.
#
# libopus and zstd are kept as unmodified upstream tarballs. Each is checked
# against its recorded SHA-256 and unpacked into the build tree, so the
# source tree never holds an edited copy and a swapped tarball fails the
# configure step.
#
# None of these targets get this project's warning set or sanitizer flags.

set(LFAC_OPUS_VERSION 1.6.1)
set(LFAC_OPUS_SHA256 6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1)
set(LFAC_ZSTD_VERSION 1.5.7)
set(LFAC_ZSTD_SHA256 eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3)

set(LFAC_TP_SRC ${CMAKE_CURRENT_BINARY_DIR}/src)

# Optimize the vendored libraries even in a Debug build. libopus warns that
# it is very slow without optimization, and every decode test
# runs through it. This applies to this directory and below only.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  add_compile_options(-O2)
endif()

function(lfac_unpack name version sha256)
  set(tarball ${CMAKE_CURRENT_SOURCE_DIR}/tarballs/${name}-${version}.tar.gz)
  if(NOT EXISTS ${tarball})
    message(FATAL_ERROR "Missing vendored tarball: ${tarball}")
  endif()
  file(SHA256 ${tarball} actual)
  if(NOT actual STREQUAL sha256)
    message(FATAL_ERROR "${name}-${version}.tar.gz has SHA-256 ${actual}, "
                        "expected ${sha256}")
  endif()
  # Unpack once per build tree. The stamp is keyed on the checksum, so a
  # replaced tarball is unpacked again.
  set(stamp ${LFAC_TP_SRC}/.${name}-${sha256})
  if(NOT EXISTS ${stamp})
    file(REMOVE_RECURSE ${LFAC_TP_SRC}/${name}-${version})
    file(ARCHIVE_EXTRACT INPUT ${tarball} DESTINATION ${LFAC_TP_SRC})
    file(TOUCH ${stamp})
  endif()
endfunction()

# --- libopus, float build ---------------------------------------------------
lfac_unpack(opus ${LFAC_OPUS_VERSION} ${LFAC_OPUS_SHA256})
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_FIXED_POINT OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory(${LFAC_TP_SRC}/opus-${LFAC_OPUS_VERSION}
                 ${CMAKE_CURRENT_BINARY_DIR}/opus EXCLUDE_FROM_ALL)

# --- zstd -------------------------------------------------------------------
# Static library only. No dictionary builder: A.8 forbids dictionaries. No
# legacy formats and no threads: chunks are single modern frames.
lfac_unpack(zstd ${LFAC_ZSTD_VERSION} ${LFAC_ZSTD_SHA256})
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_DICTBUILDER OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
add_subdirectory(${LFAC_TP_SRC}/zstd-${LFAC_ZSTD_VERSION}/build/cmake
                 ${CMAKE_CURRENT_BINARY_DIR}/zstd EXCLUDE_FROM_ALL)

# --- xxHash, single header ---------------------------------------------------
add_library(lfac_xxhash INTERFACE)
target_include_directories(lfac_xxhash INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/xxhash)

# --- tiny-AES-c ---------------------------------------------------------------
# Used one ECB block at a time. The counter mode is built in liblfac from
# A.6's counter block, so nothing in this library ever increments a counter.
add_library(lfac_tinyaes STATIC tiny-aes-c/aes.c)
target_include_directories(lfac_tinyaes PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tiny-aes-c)
target_compile_options(lfac_tinyaes PRIVATE -w)
