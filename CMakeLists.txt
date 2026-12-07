# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
cmake_minimum_required(VERSION 3.20)
project(lfac VERSION 0.1.0 LANGUAGES C)

option(LFAC_SANITIZE "Build this project's code with ASan and UBSan" OFF)
option(LFAC_WERROR "Treat compiler warnings as errors" ON)
option(LFAC_FUZZ "Build the fuzz targets with libFuzzer (needs a clang that ships it)" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug)
endif()

set(LFAC_WARNINGS -Wall -Wextra -Wpedantic -Wconversion -Wshadow
                  -Wstrict-prototypes -Wmissing-prototypes)
if(LFAC_WERROR)
  list(APPEND LFAC_WARNINGS -Werror)
endif()

# Settings for this project's own targets. They are applied per target and
# not globally, so the vendored libraries build with their upstream
# defaults: libopus and zstd are not written to strict C11, and are not
# held to this warning set.
function(lfac_target_defaults target)
  # C11 with no compiler extensions, so the code builds the same way
  # under every compiler the project targets.
  set_target_properties(${target} PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_compile_options(${target} PRIVATE ${LFAC_WARNINGS})
  if(LFAC_SANITIZE)
    target_compile_options(${target} PRIVATE
      -fsanitize=address,undefined -fno-sanitize-recover=undefined
      -fno-omit-frame-pointer)
    target_link_options(${target} PUBLIC -fsanitize=address,undefined)
  endif()
  if(LFAC_FUZZ)
    # Coverage instrumentation for libFuzzer, on this project's code only.
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link)
    target_link_options(${target} PUBLIC -fsanitize=fuzzer-no-link)
  endif()
endfunction()

add_subdirectory(third_party)

add_library(lfac STATIC
  src/varint.c
  src/hash.c
  src/hash_xxh.c
  src/header.c
  src/section.c
  src/reader.c
  src/foot.c
  src/audi.c
  src/sync.c
  src/cbor.c
  src/meta.c
  src/writer.c
  src/chap.c
  src/seek.c
  src/text.c
  src/chunk.c
  src/crypt.c
  src/protect.c
)
target_include_directories(lfac PUBLIC include PRIVATE src)
target_link_libraries(lfac PRIVATE lfac_xxhash libzstd_static lfac_tinyaes)
if(UNIX)
  target_link_libraries(lfac PUBLIC m) # ldexp, for half-float decoding
endif()
lfac_target_defaults(lfac)
# hash_xxh.c is the only file that includes the xxHash header. Third-party
# code is not held to this project's warning set.
set_source_files_properties(src/hash_xxh.c PROPERTIES COMPILE_OPTIONS "-w")

add_subdirectory(tools)

enable_testing()
add_subdirectory(tests/unit)
add_subdirectory(tests/tools)
add_subdirectory(tests/fuzz)
add_subdirectory(bench)

# The tests/gen environment check runs when a Python with the pinned
# packages is available. See tests/gen/README.md for the setup.
set(LFAC_GEN_PYTHON "${PROJECT_SOURCE_DIR}/.venv/bin/python" CACHE FILEPATH
    "Python interpreter with tests/gen/requirements.txt installed")
if(EXISTS "${LFAC_GEN_PYTHON}")
  add_test(NAME gen_check_env
           COMMAND "${LFAC_GEN_PYTHON}" "${PROJECT_SOURCE_DIR}/tests/gen/check_env.py")
  add_test(NAME gen_unit
           COMMAND "${LFAC_GEN_PYTHON}" -m unittest discover -s "${PROJECT_SOURCE_DIR}/tests/gen")
  # The discovery above also runs the tests that drive the C tools. They
  # need to know where the tools were built, and they skip without it.
  set_tests_properties(gen_unit PROPERTIES
    ENVIRONMENT "LFAC_TOOLS_DIR=$<TARGET_FILE_DIR:lfacconform>;LFAC_TEST_TOOLS_DIR=$<TARGET_FILE_DIR:refdecode>;LFAC_FUZZ_DIR=$<$<NOT:$<BOOL:${LFAC_FUZZ}>>:$<TARGET_FILE_DIR:fuzz_meta>>")
else()
  message(WARNING "No Python at ${LFAC_GEN_PYTHON}: the tests/gen environment "
                  "check is not run.")
endif()
