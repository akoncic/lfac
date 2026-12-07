# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# One executable per test file. Each returns non-zero if any check failed.
# The tests reach into src/ because the primitives they test are internal.
function(lfac_unit_test name)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE lfac ${ARGN})
  target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/src)
  lfac_target_defaults(${name})
  add_test(NAME ${name} COMMAND ${name})
endfunction()

lfac_unit_test(test_le)
lfac_unit_test(test_align)
lfac_unit_test(test_varint)
lfac_unit_test(test_crc32)
lfac_unit_test(test_xxh64)

# Proves the vendored libraries build, link, and are the pinned versions.
lfac_unit_test(test_third_party opus libzstd_static lfac_tinyaes)
lfac_unit_test(test_meta)
# The A.6 and A.8 known-answer vectors.
lfac_unit_test(test_crypt lfac_tinyaes)
