# SPDX-License-Identifier: GPL-2.0-or-later
#
# libmoonfin_aml, amlplay and the unit tests.
#
# Build (in the moonfin-build container; build trees in /build, never /out):
#   docker exec moonfin-build cmake -S /repo/player -B /build/player -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=/repo/toolchain/cmake/coreelec-aarch64.cmake -DCMAKE_BUILD_TYPE=Release
#   docker exec moonfin-build cmake --build /build/player
#   docker exec moonfin-build ctest --test-dir /build/player --output-on-failure
#
# Modules. The core (src/core, src/demux) is fixed here. Each module
# directory (src/video, src/audio, src/sync, src/subs, src/display) belongs
# to its track and is added without touching this file:
#   - by default every *.c and *.cpp in the directory is compiled into the
#     library;
#   - a directory that needs more (other libraries, compile flags, a subset
#     of files) puts a module.cmake in it. It is included after the
#     moonfin_aml target exists and replaces the default glob; it calls
#     target_sources(moonfin_aml PRIVATE ...) and, for libraries,
#     maml_module_pkg(<pkg-config names>) or target_link_libraries.
# Each directory must define its factory function (create_video_out,
# create_audio_out, create_av_sync, create_subtitle_dec, create_display).
cmake_minimum_required(VERSION 3.20)
project(moonfin_aml C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(MAML_BUILD_TESTS "Build the unit tests" ON)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil)
pkg_check_modules(LIBDRM REQUIRED IMPORTED_TARGET libdrm)

# The box's libavutil, libavcodec and libasound use libm symbols at
# GLIBC_2.43/2.44, which the container's glibc lacks; the box resolves them
#.
add_link_options(-Wl,--allow-shlib-undefined)

set(MAML_WARNINGS -Wall -Wextra -Wno-unused-parameter)

# ---- core: C API, control/event threads, state machine, queues, demux
add_library(maml_core OBJECT
  src/core/api.cpp
  src/core/events.cpp
  src/core/hw.cpp
  src/core/json.cpp
  src/core/log.cpp
  src/core/options.cpp
  src/core/packet_queue.cpp
  src/core/player.cpp
  src/core/state.cpp
  src/demux/demuxer.cpp
  # External subtitle files (options "external_subtitles"): the core reads
  # them, so the loader is part of the core; src/subs/module.cmake then
  # leaves it out of its own sources.
  src/subs/external_subs.cpp)
target_include_directories(maml_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src/internal
  ${CMAKE_CURRENT_SOURCE_DIR}/src/core
  ${CMAKE_CURRENT_SOURCE_DIR}/src/demux)
target_compile_options(maml_core PRIVATE ${MAML_WARNINGS} -fvisibility=hidden -fvisibility-inlines-hidden)
target_link_libraries(maml_core PUBLIC PkgConfig::FFMPEG Threads::Threads)

# ---- the library
add_library(moonfin_aml SHARED $<TARGET_OBJECTS:maml_core>)
target_include_directories(moonfin_aml PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src/internal)
target_include_directories(moonfin_aml INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(moonfin_aml PRIVATE ${MAML_WARNINGS} -fvisibility=hidden -fvisibility-inlines-hidden)
target_link_libraries(moonfin_aml PRIVATE PkgConfig::FFMPEG Threads::Threads)
target_link_options(moonfin_aml PRIVATE -Wl,--no-undefined -Wl,--as-needed)
set_target_properties(moonfin_aml PROPERTIES OUTPUT_NAME moonfin_aml)

# For module.cmake files: link pkg-config packages into the library.
function(maml_module_pkg)
  foreach(pkg ${ARGN})
    string(MAKE_C_IDENTIFIER "MAML_PKG_${pkg}" var)
    pkg_check_modules(${var} REQUIRED IMPORTED_TARGET ${pkg})
    target_link_libraries(moonfin_aml PRIVATE PkgConfig::${var})
  endforeach()
endfunction()

foreach(module video audio sync subs display)
  set(dir ${CMAKE_CURRENT_SOURCE_DIR}/src/${module})
  if(EXISTS ${dir}/module.cmake)
    include(${dir}/module.cmake)
  else()
    file(GLOB module_sources CONFIGURE_DEPENDS ${dir}/*.c ${dir}/*.cpp)
    if(NOT module_sources)
      message(FATAL_ERROR "src/${module} has no sources and no module.cmake")
    endif()
    target_sources(moonfin_aml PRIVATE ${module_sources})
  endif()
endforeach()

# ---- amlplay
add_executable(amlplay cli/amlplay.cpp)
target_compile_options(amlplay PRIVATE ${MAML_WARNINGS})
target_link_libraries(amlplay PRIVATE moonfin_aml PkgConfig::LIBDRM Threads::Threads)
set_target_properties(amlplay PROPERTIES BUILD_RPATH "\$ORIGIN" INSTALL_RPATH "\$ORIGIN")

install(TARGETS moonfin_aml amlplay LIBRARY DESTINATION . RUNTIME DESTINATION .)
install(FILES include/moonfin_aml.h DESTINATION include)

# ---- tests
if(MAML_BUILD_TESTS)
  enable_testing()
  # The tests run in the build container with the box's own loader and
  # libraries from the sysroot (the container's glibc is older than the
  # box's). A native build runs them directly.
  set(MAML_TEST_RUNNER "")
  if(CMAKE_SYSROOT AND EXISTS ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1)
    set(MAML_TEST_RUNNER ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1 --library-path
                         ${CMAKE_SYSROOT}/usr/lib:${CMAKE_CURRENT_BINARY_DIR})
  endif()

  set(MAML_FAKES
    test/fakes/fake_audio_out.cpp
    test/fakes/fake_av_sync.cpp
    test/fakes/fake_display.cpp
    test/fakes/fake_subtitle_dec.cpp
    test/fakes/fake_video_out.cpp)

  function(maml_test name)
    add_executable(${name} test/${name}.cpp ${ARGN})
    target_compile_options(${name} PRIVATE ${MAML_WARNINGS})
    target_include_directories(${name} PRIVATE test)
    target_link_libraries(${name} PRIVATE maml_core)
    add_test(NAME ${name} COMMAND ${MAML_TEST_RUNNER} $<TARGET_FILE:${name}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 120)
  endfunction()

  maml_test(test_unit ${MAML_FAKES})
  maml_test(test_demux ${MAML_FAKES})
  maml_test(test_player ${MAML_FAKES})

  # The hardware access layer under MAML_FAKE_HW=1, with its own sysfs
  # root and record file in the build tree (removed first by a fixture).
  maml_test(test_hw ${MAML_FAKES})
  set(MAML_TEST_SYSFS ${CMAKE_CURRENT_BINARY_DIR}/fake-sysfs-test_hw)
  set(MAML_TEST_HWLOG ${CMAKE_CURRENT_BINARY_DIR}/fake-hw-test_hw.jsonl)
  add_test(NAME test_hw_clean COMMAND ${CMAKE_COMMAND} -E rm -rf ${MAML_TEST_SYSFS} ${MAML_TEST_HWLOG})
  set_tests_properties(test_hw_clean PROPERTIES FIXTURES_SETUP hw_clean)
  set_tests_properties(test_hw PROPERTIES FIXTURES_REQUIRED hw_clean ENVIRONMENT
                       "MAML_FAKE_HW=1;MAML_SYSFS_ROOT=${MAML_TEST_SYSFS};MAML_FAKE_HW_LOG=${MAML_TEST_HWLOG}")

  # Wraps real ffmpeg-made clips in a Dolby Vision Profile 7 or 8.1 layout,
  # with HDR10+ SEI and a cover attachment on request (test/media/make_media.sh,
  # test/e2e/make_shape_clips.sh). Not a test by itself.
  # The Dolby Vision RPUs and the emulation prevention come from the video
  # module's test generator (src/video/test/bitwriter.h, bitstream.cpp).
  add_executable(make_dv_clip test/make_dv_clip.cpp src/video/bitstream.cpp)
  target_include_directories(make_dv_clip PRIVATE test src/video src/video/test src/internal)
  target_link_libraries(make_dv_clip PRIVATE PkgConfig::FFMPEG)

  # Demux and amlplay on the ffmpeg-made clips, when they exist
  # (MAML_TEST_MEDIA_DIR, default /out/media/video).
  set(MAML_TEST_MEDIA_DIR /out/media/video CACHE PATH "Clips from test/media/make_media.sh")
  maml_test(test_media ${MAML_FAKES})
  set_tests_properties(test_media PROPERTIES ENVIRONMENT "MAML_TEST_MEDIA_DIR=${MAML_TEST_MEDIA_DIR}"
                       SKIP_RETURN_CODE 77)

  # Clips shaped like real titles end to end (test/e2e): amlplay with every real module
  # on the fake hardware, play/seek/pause/audio and subtitle switch/stop and
  # the full restore check, plus an HTTP run with the token header. Needs
  # the clips of test/e2e/make_shape_clips.sh (MAML_SHAPES_MEDIA_DIR); skipped
  # without them. About 2.5 minutes.
  set(MAML_SHAPES_MEDIA_DIR /out/media/shapes CACHE PATH "Clips from test/e2e/make_shape_clips.sh")
  find_program(MAML_PYTHON3 python3)
  if(MAML_PYTHON3)
    add_test(NAME title_shapes
             COMMAND ${MAML_PYTHON3} -I ${CMAKE_CURRENT_SOURCE_DIR}/test/e2e/run_shapes.py
                     --build ${CMAKE_CURRENT_BINARY_DIR} --media ${MAML_SHAPES_MEDIA_DIR}
                     --out ${CMAKE_CURRENT_BINARY_DIR}/g1-shapes)
    set_tests_properties(title_shapes PROPERTIES TIMEOUT 900 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)

    # Live television that changes its source while it plays. Skipped without
    # the clips of test/e2e/make_live_clips.sh.
    set(MAML_LIVE_MEDIA_DIR /out/media/live CACHE PATH "Clips from test/e2e/make_live_clips.sh")
    add_test(NAME live_sources
             COMMAND ${MAML_PYTHON3} -I ${CMAKE_CURRENT_SOURCE_DIR}/test/e2e/run_live.py
                     --build ${CMAKE_CURRENT_BINARY_DIR} --media ${MAML_LIVE_MEDIA_DIR}
                     --out ${CMAKE_CURRENT_BINARY_DIR}/live-sources)
    set_tests_properties(live_sources PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
  endif()

  # amlplay against the real library build (stub or real modules) on the
  # generated sample: track dump only, no DRM.
  add_executable(make_sample test/make_sample.cpp)
  target_include_directories(make_sample PRIVATE test)
  add_test(NAME make_sample COMMAND ${MAML_TEST_RUNNER} $<TARGET_FILE:make_sample> ${CMAKE_CURRENT_BINARY_DIR}/sample.mkv)
  set_tests_properties(make_sample PROPERTIES FIXTURES_SETUP sample)
  add_test(NAME amlplay_dump_tracks
           COMMAND ${MAML_TEST_RUNNER} $<TARGET_FILE:amlplay> ${CMAKE_CURRENT_BINARY_DIR}/sample.mkv --dump-tracks)
  set_tests_properties(amlplay_dump_tracks PROPERTIES FIXTURES_REQUIRED sample TIMEOUT 60
                       PASS_REGULAR_EXPRESSION "\"dv_profile\":7,\"dv_level\":6,\"rpu_present\":true,\"el_present\":true")
  # amlplay end to end with the stub modules and the fake hardware layer:
  # 3 s of playback, a pause, a seek, a subtitle switch and stop.
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/amlplay_fake.script
       "500 pause\n900 seek 7000\n1300 play\n1500 sub 3\n2000 state\n3000 stop\n")
  add_test(NAME amlplay_fake_hw
           COMMAND ${MAML_TEST_RUNNER} $<TARGET_FILE:amlplay> ${CMAKE_CURRENT_BINARY_DIR}/sample.mkv
                   --seek-script ${CMAKE_CURRENT_BINARY_DIR}/amlplay_fake.script --seconds 8)
  set_tests_properties(amlplay_fake_hw PROPERTIES FIXTURES_REQUIRED sample TIMEOUT 60
                       ENVIRONMENT "MAML_FAKE_HW=1;MAML_SYSFS_ROOT=${CMAKE_CURRENT_BINARY_DIR}/fake-sysfs-amlplay"
                       PASS_REGULAR_EXPRESSION "\"type\":\"amlplay_state\".*\"state\":\"ended\",\"reason\":\"stopped\""
                       FAIL_REGULAR_EXPRESSION "\"state\":\"error\"")
endif()
