# SPDX-License-Identifier: GPL-2.0-or-later
#
# Tests of src/sync: AvSync on a scripted audio clock (simulated
# time), and A/V sync end to end with the real audio output on the fake
# ALSA sink and a simulated video pacing thread (real time, about 40 s).
if(MAML_BUILD_TESTS)
  enable_testing()
  add_executable(test_sync ${MAML_SYNC_DIR}/tests/test_sync.cpp ${MAML_SYNC_SOURCES} ${MAML_AUDIO_SOURCES}
                 ${MAML_OTHER_FAKES})
  target_compile_options(test_sync PRIVATE ${MAML_WARNINGS})
  target_include_directories(test_sync PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/test ${MAML_AUDIO_DIR} ${MAML_AUDIO_DIR}/tests)
  target_link_libraries(test_sync PRIVATE maml_core PkgConfig::MAML_TEST_AUDIO_LIBS)
  add_test(NAME test_sync COMMAND ${MAML_MODULE_TEST_RUNNER} $<TARGET_FILE:test_sync>)
  set_tests_properties(test_sync PROPERTIES RUN_SERIAL TRUE TIMEOUT 300 SKIP_RETURN_CODE 77 ENVIRONMENT
    "MAML_TEST_AUDIO_MEDIA=${MAML_TEST_AUDIO_MEDIA};MAML_TEST_OUT=${CMAKE_CURRENT_BINARY_DIR}/test_sync.out")
endif()
