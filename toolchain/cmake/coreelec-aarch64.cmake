# CMake toolchain file for CoreELEC 22.0-Piers nightly 20261224 on the AM9 Pro (aarch64).
# Use inside the moonfin-build container (toolchain/setup-container.sh), whose
# native compilers are aarch64; the sysroot (capture-sysroot.sh, then
# fetch-headers.sh) supplies the box's libraries and the headers for them.
#
#   cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=/repo/toolchain/cmake/coreelec-aarch64.cmake ...
#
# MOONFIN_SYSROOT (cache or environment) overrides the default /out/sysroot.
# MOONFIN_USE_CLANG=ON switches to clang/clang++, still linking with GNU ld:
# trixie's ld.lld 19 rejects the box's libdrm ("version definition index 0
# ... out of bounds"), GNU ld 2.44 accepts it.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(NOT MOONFIN_SYSROOT)
  if(DEFINED ENV{MOONFIN_SYSROOT})
    set(MOONFIN_SYSROOT "$ENV{MOONFIN_SYSROOT}")
  else()
    set(MOONFIN_SYSROOT /out/sysroot)
  endif()
endif()
set(MOONFIN_SYSROOT "${MOONFIN_SYSROOT}" CACHE PATH "CoreELEC sysroot")
# try_compile projects inherit these.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES MOONFIN_SYSROOT MOONFIN_USE_CLANG)

if(MOONFIN_USE_CLANG)
  set(CMAKE_C_COMPILER clang)
  set(CMAKE_CXX_COMPILER clang++)
  set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
  set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
  set(_moonfin_ld "-fuse-ld=bfd")
else()
  set(CMAKE_C_COMPILER gcc)
  set(CMAKE_CXX_COMPILER g++)
  set(_moonfin_ld "")
endif()

set(CMAKE_SYSROOT "${MOONFIN_SYSROOT}")

# CoreELEC builds its packages for cortex-a53+crc (Amlogic-no options); match it.
set(CMAKE_C_FLAGS_INIT "-mcpu=cortex-a53+crc")
set(CMAKE_CXX_FLAGS_INIT "-mcpu=cortex-a53+crc")

# The box keeps every library in /usr/lib (/lib is a link to it). rpath-link
# lets the linker follow DT_NEEDED chains of the box libraries in the sysroot.
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_moonfin_ld} -Wl,-rpath-link,${MOONFIN_SYSROOT}/usr/lib")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_moonfin_ld} -Wl,-rpath-link,${MOONFIN_SYSROOT}/usr/lib")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_moonfin_ld} -Wl,-rpath-link,${MOONFIN_SYSROOT}/usr/lib")

set(CMAKE_FIND_ROOT_PATH "${MOONFIN_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_LIBRARY_ARCHITECTURE "")

# pkg-config sees only the sysroot's .pc files, with paths prefixed by it.
set(ENV{PKG_CONFIG_DIR} "")
set(ENV{PKG_CONFIG_LIBDIR} "${MOONFIN_SYSROOT}/usr/lib/pkgconfig:${MOONFIN_SYSROOT}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${MOONFIN_SYSROOT}")
