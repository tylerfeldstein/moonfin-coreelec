# SPDX-License-Identifier: GPL-2.0-or-later
#
# src/sync: A/V sync. Included by the player's CMakeLists.txt after
# the moonfin_aml target exists.
set(MAML_SYNC_DIR ${CMAKE_CURRENT_LIST_DIR})
set(MAML_SYNC_SOURCES ${MAML_SYNC_DIR}/av_sync.cpp)
target_sources(moonfin_aml PRIVATE ${MAML_SYNC_SOURCES})

include(${MAML_SYNC_DIR}/tests/tests.cmake)
