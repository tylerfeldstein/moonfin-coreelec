# SPDX-License-Identifier: GPL-2.0-or-later
#
# src/audio: the audio output. Included by the player's
# CMakeLists.txt after the moonfin_aml target exists.
set(MAML_AUDIO_DIR ${CMAKE_CURRENT_LIST_DIR})
set(MAML_AUDIO_SOURCES
  ${MAML_AUDIO_DIR}/alsa_sink.cpp
  ${MAML_AUDIO_DIR}/audio_out.cpp
  ${MAML_AUDIO_DIR}/audio_route.cpp
  ${MAML_AUDIO_DIR}/fake_sink.cpp
  ${MAML_AUDIO_DIR}/iec_packer.cpp
  ${MAML_AUDIO_DIR}/mixer.cpp
  ${MAML_AUDIO_DIR}/pcm_decoder.cpp)
target_sources(moonfin_aml PRIVATE ${MAML_AUDIO_SOURCES})
# libasound and libswresample from the box (the link needs
# --allow-shlib-undefined, set for the whole player).
maml_module_pkg(alsa libswresample)

include(${MAML_AUDIO_DIR}/tests/tests.cmake)
