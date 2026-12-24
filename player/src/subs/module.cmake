# SPDX-License-Identifier: GPL-2.0-or-later
#
# src/subs: the subtitle decoder, its text helpers and the
# external subtitle loader, plus their tests. Included by the top-level
# CMakeLists after the moonfin_aml target exists. Needs only libavformat,
# libavcodec and libavutil, which the library links already.
set(MAML_SUBS_DIR ${CMAKE_CURRENT_LIST_DIR})
set(MAML_SUBS_SOURCES
  ${MAML_SUBS_DIR}/subtitle_dec.cpp
  ${MAML_SUBS_DIR}/text_cues.cpp)
# external_subs.cpp is compiled into maml_core (the core reads external
# subtitle files).
# The check below keeps this directory buildable on a core without it.
get_target_property(maml_core_sources maml_core SOURCES)
if(NOT "src/subs/external_subs.cpp" IN_LIST maml_core_sources)
  list(APPEND MAML_SUBS_SOURCES ${MAML_SUBS_DIR}/external_subs.cpp)
endif()
target_sources(moonfin_aml PRIVATE ${MAML_SUBS_SOURCES})

if(MAML_BUILD_TESTS)
  enable_testing()
  # Same runner as the top-level tests (the box's loader and libraries from
  # the sysroot); that variable is set after this file is included.
  set(maml_subs_runner "")
  if(CMAKE_SYSROOT AND EXISTS ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1)
    set(maml_subs_runner ${CMAKE_SYSROOT}/usr/lib/ld-linux-aarch64.so.1 --library-path
                         ${CMAKE_SYSROOT}/usr/lib:${CMAKE_CURRENT_BINARY_DIR})
  endif()
  set(maml_subs_fixtures ${CMAKE_CURRENT_BINARY_DIR}/subs-fixtures)

  # The PGS fixture writer (FFmpeg has no PGS encoder).
  add_executable(make_pgs_sup ${MAML_SUBS_DIR}/test/make_pgs_sup.cpp)
  target_compile_options(make_pgs_sup PRIVATE ${MAML_WARNINGS})

  # The fixtures: text sidecars, the .sup, and clips with every subtitle
  # format made by the container's ffmpeg.
  add_test(NAME subs_fixtures
           COMMAND sh ${MAML_SUBS_DIR}/test/make_sub_fixtures.sh ${maml_subs_fixtures} $<TARGET_FILE:make_pgs_sup>)
  set_tests_properties(subs_fixtures PROPERTIES FIXTURES_SETUP subs_fixtures TIMEOUT 180)

  # Unit tests of the real module, linked with the core and the fakes of
  # the other modules (not the fake subtitle decoder).
  add_executable(test_subs ${MAML_SUBS_DIR}/test/test_subs.cpp ${MAML_SUBS_SOURCES}
                 test/fakes/fake_audio_out.cpp test/fakes/fake_av_sync.cpp test/fakes/fake_display.cpp
                 test/fakes/fake_video_out.cpp)
  target_compile_options(test_subs PRIVATE ${MAML_WARNINGS})
  target_include_directories(test_subs PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/test ${MAML_SUBS_DIR} ${MAML_SUBS_DIR}/test)
  target_link_libraries(test_subs PRIVATE maml_core)
  add_test(NAME test_subs COMMAND ${maml_subs_runner} $<TARGET_FILE:test_subs>)
  set_tests_properties(test_subs PROPERTIES FIXTURES_REQUIRED subs_fixtures TIMEOUT 120
                       ENVIRONMENT "MAML_SUBS_FIXTURES=${maml_subs_fixtures}")

  # subplay: the evidence client. Plays a clip through the public API with
  # MAML_FAKE_HW=1, prints every event with its arrival time, writes each
  # bitmap part as a PAM image, and checks cue times against the position.
  add_executable(subplay ${MAML_SUBS_DIR}/test/subplay.cpp)
  target_compile_options(subplay PRIVATE ${MAML_WARNINGS})
  target_link_libraries(subplay PRIVATE moonfin_aml Threads::Threads)
  set_target_properties(subplay PROPERTIES BUILD_RPATH "\$ORIGIN")
  # Each case: name, url, subtitle index, then subplay options. The
  # expected first-pass cues are the fixture schedule (make_sub_fixtures.sh);
  # the DVB clip in MPEG-TS has its picture 21 ms later than the source.
  set(F ${maml_subs_fixtures})
  set(TEXT_CUES "500:1500,2000:3000,4000:5500")
  set(PGS_CUES "1000,2000:clear,3000,4500:clear")
  set(maml_subplay_cases
    "text|${F}/subs_all.mkv|2|--expect|${TEXT_CUES}"
    "ass|${F}/subs_all.mkv|3|--expect|${TEXT_CUES}"
    "webvtt|${F}/subs_all.mkv|4|--expect|${TEXT_CUES}"
    "pgs|${F}/subs_all.mkv|5|--expect|${PGS_CUES}"
    "dvd|${F}/subs_all.mkv|6|--expect|1000:1989,3000:4490"
    "dvb|${F}/subs_dvb.ts|2|--expect|1021,2021:clear,3021,4521:clear"
    "movtext|${F}/subs_movtext.mp4|2|--expect|${TEXT_CUES}"
    # The demuxer reads up to max_ahead_ms (8 s) past the picture, so the
    # whole 6 s clip's cues arrive in the first pass, each before its time.
    # Seek from 1.5 s to 3.5 s: the show at 3000 is on screen at the target
    # and comes again, then its clear.
    "pgs_seek|${F}/subs_all.mkv|5|--expect|${PGS_CUES}|--seek|1500:3500|--expect-after|3000,4500:clear"
    "text_seek|${F}/subs_all.mkv|2|--expect|${TEXT_CUES}|--seek|1500:2500|--expect-after|2000:3000,4000:5500"
    # Switch from SRT to PGS at 1.2 s: the PGS show at 1000 is on screen.
    "switch|${F}/subs_all.mkv|2|--expect|${TEXT_CUES}|--switch|1200:5|--expect-after|${PGS_CUES}")
  # External subtitle files: only when the core reads them (it does since
  # the core). subs_all.mkv has streams 0-6, so the two
  # files are tracks 7 (SRT) and 8 (PGS .sup).
  if("src/subs/external_subs.cpp" IN_LIST maml_core_sources)
    set(EXT "\"external_subtitles\":[{\"url\":\"${F}/subs.srt\",\"language\":\"eng\"},{\"url\":\"file:${F}/pgs.sup\",\"language\":\"fre\",\"forced\":true}]")
    list(APPEND maml_subplay_cases
      "ext_srt|${F}/subs_all.mkv|7|--options|${EXT}|--expect|${TEXT_CUES}"
      "ext_sup_seek|${F}/subs_all.mkv|8|--options|${EXT}|--expect|${PGS_CUES}|--seek|1500:3500|--expect-after|3000,4500:clear"
      "ext_switch|${F}/subs_all.mkv|2|--options|${EXT}|--expect|${TEXT_CUES}|--switch|1200:8|--expect-after|${PGS_CUES}")
  endif()
  foreach(case ${maml_subplay_cases})
    string(REPLACE "|" ";" args "${case}")
    list(POP_FRONT args name url index)
    add_test(NAME subplay_${name}
             COMMAND ${maml_subs_runner} $<TARGET_FILE:subplay> ${url} ${index} ${CMAKE_CURRENT_BINARY_DIR}/subplay-${name}
                     ${args})
    set_tests_properties(subplay_${name} PROPERTIES FIXTURES_REQUIRED subs_fixtures TIMEOUT 60
                         ENVIRONMENT "MAML_FAKE_HW=1;MAML_SYSFS_ROOT=${CMAKE_CURRENT_BINARY_DIR}/fake-sysfs-subplay-${name}")
  endforeach()
endif()
