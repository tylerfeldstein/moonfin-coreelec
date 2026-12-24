# SPDX-License-Identifier: GPL-2.0-or-later
#
# src/video: libamcodec, /dev/video10, the Dolby Vision and
# HDR controls, the bitstream conversion and the fake decoder used under
# MAML_FAKE_HW=1. Included by the top-level CMakeLists after the moonfin_aml
# target exists, before src/display.
set(MAML_VIDEO_DIR ${CMAKE_CURRENT_LIST_DIR})
set(MAML_VIDEO_SOURCES
  ${MAML_VIDEO_DIR}/video_out_aml.cpp
  ${MAML_VIDEO_DIR}/bitstream.cpp
  ${MAML_VIDEO_DIR}/dovi_rpu.cpp
  ${MAML_VIDEO_DIR}/hevc_sps.cpp
  ${MAML_VIDEO_DIR}/aml_hw_real.cpp
  ${MAML_VIDEO_DIR}/aml_hw_fake.cpp)
target_sources(moonfin_aml PRIVATE ${MAML_VIDEO_SOURCES})
maml_module_pkg(libamcodec)
# libamcodec's headers are in include/amcodec and include each other by
# their bare names (codec.h includes codec_type.h).
find_path(MAML_AMCODEC_INCLUDE codec.h PATH_SUFFIXES amcodec REQUIRED)
target_include_directories(moonfin_aml PRIVATE ${MAML_AMCODEC_INCLUDE})

# Tests of both modules, defined here and called from src/display/module.cmake
# once the display sources are known.
function(maml_av_tests)
  if(NOT MAML_BUILD_TESTS)
    return()
  endif()
  enable_testing()
  set(runner "")
  if(CMAKE_SYSROOT AND EXISTS ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1)
    set(runner ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1 --library-path
               ${CMAKE_SYSROOT}/usr/lib:${CMAKE_CURRENT_BINARY_DIR})
  endif()
  set(fakes test/fakes/fake_audio_out.cpp test/fakes/fake_subtitle_dec.cpp)
  set(media /out/media/video)
  if(DEFINED MAML_TEST_MEDIA_DIR)
    set(media ${MAML_TEST_MEDIA_DIR})
  endif()
  # Unit tests: bitstream, RPU, SPS, display policy.
  add_executable(test_video_unit ${MAML_VIDEO_DIR}/test/test_video_unit.cpp
                 ${MAML_VIDEO_DIR}/bitstream.cpp ${MAML_VIDEO_DIR}/dovi_rpu.cpp ${MAML_VIDEO_DIR}/hevc_sps.cpp
                 ${MAML_DISPLAY_DIR}/display_policy.cpp ${MAML_DISPLAY_DIR}/drm_real.cpp ${MAML_DISPLAY_DIR}/drm_fake.cpp
                 ${fakes} test/fakes/fake_av_sync.cpp test/fakes/fake_display.cpp test/fakes/fake_video_out.cpp)
  target_compile_options(test_video_unit PRIVATE ${MAML_WARNINGS})
  target_include_directories(test_video_unit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/test ${MAML_VIDEO_DIR}
                             ${MAML_VIDEO_DIR}/test ${MAML_DISPLAY_DIR})
  target_link_libraries(test_video_unit PRIVATE maml_core PkgConfig::LIBDRM)
  add_test(NAME test_video_unit COMMAND ${runner} $<TARGET_FILE:test_video_unit>)
  set_tests_properties(test_video_unit PROPERTIES TIMEOUT 60 ENVIRONMENT "MAML_TEST_MEDIA_DIR=${media}")

  # The modules against the fake hardware: every path's codec_init,
  # CRTC writes, sysfs writes, modeset, axis and restore, from the record.
  add_executable(test_video_hw ${MAML_VIDEO_DIR}/test/test_video_hw.cpp ${MAML_VIDEO_SOURCES}
                 ${MAML_DISPLAY_SOURCES} ${fakes} test/fakes/fake_av_sync.cpp)
  target_compile_options(test_video_hw PRIVATE ${MAML_WARNINGS})
  target_include_directories(test_video_hw PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/test ${MAML_VIDEO_DIR}
                             ${MAML_VIDEO_DIR}/test ${MAML_DISPLAY_DIR} ${MAML_AMCODEC_INCLUDE})
  target_link_libraries(test_video_hw PRIVATE maml_core PkgConfig::LIBDRM PkgConfig::MAML_PKG_libamcodec)
  set(sysfs ${CMAKE_CURRENT_BINARY_DIR}/fake-sysfs-test_video_hw)
  add_test(NAME test_video_hw COMMAND ${runner} $<TARGET_FILE:test_video_hw> ${sysfs}
                                      ${CMAKE_CURRENT_BINARY_DIR}/video-hw-records)
  set_tests_properties(test_video_hw PROPERTIES TIMEOUT 300
                       ENVIRONMENT "MAML_FAKE_HW=1;MAML_HDMI_SETTLE_MS=300;MAML_TEST_MEDIA_DIR=${media}")
endfunction()
