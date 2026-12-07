# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# Programs that support the tests. None of them is part of the format's
# tooling, and none links liblfac: each is an independent check on it.

# Makes the checked-in packet fixtures. Built so that it stays buildable,
# but never run by the tests: see tests/fixtures/packets/README.md.
add_executable(mkpackets mkpackets.c)
target_link_libraries(mkpackets PRIVATE opus)
if(UNIX)
  target_link_libraries(mkpackets PRIVATE m)
endif()
lfac_target_defaults(mkpackets)

# A straight libopus decode of an AUDI body, with no liblfac in it.
add_executable(refdecode refdecode.c)
target_link_libraries(refdecode PRIVATE opus)
lfac_target_defaults(refdecode)

# Compares two PCM streams: best alignment and error.
add_executable(pcmcmp pcmcmp.c)
if(UNIX)
  target_link_libraries(pcmcmp PRIVATE m)
endif()
lfac_target_defaults(pcmcmp)
