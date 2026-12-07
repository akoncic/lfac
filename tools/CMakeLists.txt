# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# The command-line tools. They share a file-backed byte source. The
# conformance checker is a library so that tests can link it directly.

add_library(lfac_filesrc STATIC filesrc.c)
target_link_libraries(lfac_filesrc PUBLIC lfac)
lfac_target_defaults(lfac_filesrc)

add_library(lfac_conform STATIC conform.c)
# libopus, for the packet-header queries AUDI-FRAME-DURATION is defined by.
target_link_libraries(lfac_conform PUBLIC lfac opus)
# The checker decrypts with the library's own counter construction.
target_link_libraries(lfac_conform PRIVATE lfac_tinyaes)
# The checker reads raw bytes with the library's internal helpers.
target_include_directories(lfac_conform PRIVATE ${PROJECT_SOURCE_DIR}/src)
lfac_target_defaults(lfac_conform)

add_executable(lfacinfo lfacinfo.c)
target_link_libraries(lfacinfo PRIVATE lfac_filesrc lfac_filerw)
lfac_target_defaults(lfacinfo)

add_executable(lfacconform lfacconform.c)
target_link_libraries(lfacconform PRIVATE lfac_conform lfac_filesrc lfac_filerw)
lfac_target_defaults(lfacconform)

# The packaging-input loader, shared by lfacpack now and lfacenc later.
add_library(lfac_pkginput STATIC pkginput.c json.c)
target_link_libraries(lfac_pkginput PUBLIC lfac)
target_include_directories(lfac_pkginput PRIVATE ${PROJECT_SOURCE_DIR}/src)
lfac_target_defaults(lfac_pkginput)

# A file opened for in-place writing, and the key file reader.
add_library(lfac_filerw STATIC filerw.c)
target_link_libraries(lfac_filerw PUBLIC lfac)
lfac_target_defaults(lfac_filerw)

add_executable(lfacpack lfacpack.c)
target_link_libraries(lfacpack PRIVATE lfac_pkginput lfac_filerw)

# One source, two tools: the pass and its inverse.
add_executable(lfacprotect lfacprotect.c)
target_link_libraries(lfacprotect PRIVATE lfac_filerw)
lfac_target_defaults(lfacprotect)
add_executable(lfacunprotect lfacprotect.c)
target_compile_definitions(lfacunprotect PRIVATE LFAC_UNPROTECT)
target_link_libraries(lfacunprotect PRIVATE lfac_filerw)
lfac_target_defaults(lfacunprotect)
lfac_target_defaults(lfacpack)

add_executable(lfacdec lfacdec.c)
target_link_libraries(lfacdec PRIVATE lfac_filesrc lfac_filerw opus)
lfac_target_defaults(lfacdec)

# lfacenc is the only target that needs the audio libraries. They are
# system packages, not vendored: see third_party/README.md. Without them
# every other target still builds, and the encoder tests are skipped.
find_path(SNDFILE_INCLUDE sndfile.h)
find_library(SNDFILE_LIB sndfile)
find_path(SOXR_INCLUDE soxr.h)
find_library(SOXR_LIB soxr)
find_path(EBUR128_INCLUDE ebur128.h)
find_library(EBUR128_LIB ebur128)
if(SNDFILE_INCLUDE AND SNDFILE_LIB AND SOXR_INCLUDE AND SOXR_LIB
   AND EBUR128_INCLUDE AND EBUR128_LIB)
  add_executable(lfacenc lfacenc.c)
  target_include_directories(lfacenc SYSTEM PRIVATE
    ${SNDFILE_INCLUDE} ${SOXR_INCLUDE} ${EBUR128_INCLUDE})
  target_link_libraries(lfacenc PRIVATE
    lfac_pkginput opus ${SNDFILE_LIB} ${SOXR_LIB} ${EBUR128_LIB})
  if(UNIX)
    target_link_libraries(lfacenc PRIVATE m)
  endif()
  lfac_target_defaults(lfacenc)
else()
  message(WARNING "libsndfile, libsoxr or libebur128 was not found: lfacenc "
                  "is not built and the encoder tests are skipped.")
endif()

# What a release archive holds. lfacenc is left out when its audio libraries
# were not found.
include(GNUInstallDirs)
set(LFAC_INSTALL_TOOLS lfacinfo lfacconform lfacpack lfacprotect lfacunprotect lfacdec)
if(TARGET lfacenc)
  list(APPEND LFAC_INSTALL_TOOLS lfacenc)
endif()
install(TARGETS ${LFAC_INSTALL_TOOLS} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
