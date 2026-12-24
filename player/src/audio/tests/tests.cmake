# SPDX-License-Identifier: GPL-2.0-or-later
#
# Tests of src/audio. They link the real audio and sync modules with
# the core and the test fakes of the other modules, and run on the fake
# hardware layer: the fake ALSA sink writes what it is given to files under
# the build tree. Clips: src/audio/tests/make_audio_media.sh
# (MAML_TEST_AUDIO_MEDIA, default /out/media/audio); without them the
# media tests skip (exit 77).
if(MAML_BUILD_TESTS)
  enable_testing()
  set(MAML_MODULE_TEST_RUNNER "")
  if(CMAKE_SYSROOT AND EXISTS ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1)
    set(MAML_MODULE_TEST_RUNNER ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1 --library-path
                                ${CMAKE_SYSROOT}/usr/lib:${CMAKE_CURRENT_BINARY_DIR})
  endif()
  set(MAML_OTHER_FAKES
    ${CMAKE_CURRENT_SOURCE_DIR}/test/fakes/fake_video_out.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test/fakes/fake_display.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test/fakes/fake_subtitle_dec.cpp)
  pkg_check_modules(MAML_TEST_AUDIO_LIBS REQUIRED IMPORTED_TARGET alsa libswresample)
  set(MAML_TEST_AUDIO_MEDIA /out/media/audio CACHE PATH "Clips from src/audio/tests/make_audio_media.sh")

  add_executable(test_audio ${MAML_AUDIO_DIR}/tests/test_audio.cpp ${MAML_AUDIO_SOURCES}
                 ${CMAKE_CURRENT_SOURCE_DIR}/src/sync/av_sync.cpp ${MAML_OTHER_FAKES})
  target_compile_options(test_audio PRIVATE ${MAML_WARNINGS})
  target_include_directories(test_audio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/test ${MAML_AUDIO_DIR})
  target_link_libraries(test_audio PRIVATE maml_core PkgConfig::MAML_TEST_AUDIO_LIBS)
  add_test(NAME test_audio COMMAND ${MAML_MODULE_TEST_RUNNER} $<TARGET_FILE:test_audio>)
  set_tests_properties(test_audio PROPERTIES RUN_SERIAL TRUE TIMEOUT 300 SKIP_RETURN_CODE 77 ENVIRONMENT
    "MAML_TEST_AUDIO_MEDIA=${MAML_TEST_AUDIO_MEDIA};MAML_TEST_OUT=${CMAKE_CURRENT_BINARY_DIR}/test_audio.out")
endif()
