# SPDX-License-Identifier: GPL-2.0-or-later
#
# src/display: the output mode at the title's rate through
# atomic modesets on the DRM fd, the video window through
# /sys/class/video/axis, and the fake card used under MAML_FAKE_HW=1.
# Included by the top-level CMakeLists after the moonfin_aml target exists.
set(MAML_DISPLAY_DIR ${CMAKE_CURRENT_LIST_DIR})
set(MAML_DISPLAY_SOURCES
  ${MAML_DISPLAY_DIR}/display_aml.cpp
  ${MAML_DISPLAY_DIR}/display_policy.cpp
  ${MAML_DISPLAY_DIR}/drm_real.cpp
  ${MAML_DISPLAY_DIR}/drm_fake.cpp)
target_sources(moonfin_aml PRIVATE ${MAML_DISPLAY_SOURCES})
maml_module_pkg(libdrm)
# The video and display tests (src/video/test) build both modules; see
# src/video/module.cmake, which is included before this file.
if(COMMAND maml_av_tests)
  maml_av_tests()
endif()
