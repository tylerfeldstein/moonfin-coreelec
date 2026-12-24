# SPDX-License-Identifier: GPL-2.0-or-later
# The stand-in libmoonfin_aml.so for shell tests (shell/test/build_test.sh builds it with the toolchain file).
cmake_minimum_required(VERSION 3.20)
project(stub_moonfin_aml C)
set(CMAKE_C_STANDARD 11)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(DRM REQUIRED IMPORTED_TARGET libdrm)
set(MAML_INCLUDE "" CACHE PATH "player/include")
add_library(moonfin_aml SHARED stub_player.c)
target_include_directories(moonfin_aml PRIVATE ${MAML_INCLUDE})
target_compile_options(moonfin_aml PRIVATE -Wall -Wextra -O2 -fvisibility=hidden)
target_link_libraries(moonfin_aml PRIVATE PkgConfig::DRM Threads::Threads)
