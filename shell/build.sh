#!/usr/bin/env bash
# Build the Moonfin shell: flutter-pi at its pin with shell/patches and the plugins in shell/plugin compiled in, in the
# build container, against the libraries of the box (toolchain/).
#
#   shell/build.sh [OUT]        OUT is a path inside the container, default /out/shell (= build/shell)
#
# It leaves flutter-pi, libcec.so.8, keymap.conf, an empty Compose file and BUILD-INFO in OUT. Off in flutter-pi: gstreamer, Vulkan
# and libseat (the box has none of them). OpenGL is required, so that a missing EGL is an error and not a silent
# software build. libcec is CoreELEC's version with CoreELEC's patches and the ones in shell/libcec/patches; flutter-pi
# finds it beside itself. The player is loaded when Moonfin starts.
#
# EGL, GLESv2 and GBM all resolve to the box's libMali.so (Mali-G310), which exports the gbm_* API itself;
# the sysroot's libgbm.so links to it, so the binary's DT_NEEDED is libMali.so and no libgbm.so.1 is needed on the box.
set -euo pipefail

FLUTTER_PI_URL=https://github.com/ardera/flutter-pi.git
FLUTTER_PI_COMMIT=edda7f9a216a2fd60586ef350aac84ebaa847bb0

if [ "${1:-}" != "--in-container" ]; then
  exec docker exec moonfin-build bash /repo/shell/build.sh --in-container "${1:-/out/shell}"
fi
OUT=${2:-/out/shell}

M=/repo
W=/build/shell
SRC=$W/flutter-pi
SYSROOT=$W/sysroot
BLD=$W/build
mkdir -p "$W"

log() { echo "== $*"; }

# 1. flutter-pi at the pin.
if [ ! -d "$SRC/.git" ]; then
  log "clone flutter-pi"
  timeout 600 git clone -q "$FLUTTER_PI_URL" "$SRC"
fi
if ! git -C "$SRC" cat-file -e "$FLUTTER_PI_COMMIT^{commit}" 2>/dev/null; then
  timeout 600 git -C "$SRC" fetch -q origin
fi
git -C "$SRC" checkout -q -f --detach "$FLUTTER_PI_COMMIT"
git -C "$SRC" clean -q -fdx
head=$(git -C "$SRC" rev-parse HEAD)
[ "$head" = "$FLUTTER_PI_COMMIT" ] || { echo "flutter-pi is at $head, want $FLUTTER_PI_COMMIT" >&2; exit 1; }
log "flutter-pi $head"
# Patches in shell/patches/, applied in name order.
PATCHES=""
for p in $M/shell/patches/*.patch; do
  [ -e "$p" ] || continue
  git -C "$SRC" apply --whitespace=nowarn "$p"
  PATCHES="$PATCHES $(basename "$p")@$(sha256sum "$p" | cut -c1-12)"
  log "applied $(basename "$p")"
done

# 2. A copy of the sysroot inside the container: a shared folder is slow, and on a Mac case-insensitive.
[ -f /out/sysroot/usr/lib/libc.so.6 ] || { echo "no /out/sysroot; run toolchain/capture-sysroot.sh and fetch-headers.sh" >&2; exit 1; }
want_id=$(cat /out/sysroot/BOX-IDENTITY /out/sysroot/FETCHED-FILES | sha256sum | cut -d' ' -f1)
if [ ! -f "$SYSROOT/.source-id" ] || [ "$(cat "$SYSROOT/.source-id")" != "$want_id" ]; then
  log "copy sysroot"
  rm -rf "$SYSROOT"
  cp -a /out/sysroot "$SYSROOT"
  echo "$want_id" > "$SYSROOT/.source-id"
fi
[ -f "$SYSROOT/usr/include/libcec/cecc.h" ] || { echo "sysroot has no libcec" >&2; exit 1; }
[ -f "$M/player/include/moonfin_aml.h" ] || { echo "no player/include/moonfin_aml.h" >&2; exit 1; }

# 3. libcec, as CoreELEC's recipe builds it (toolchain/fetch-headers.sh fetched the source and the recipe), with our
# patches on top.
CEC=$W/libcec
RECIPES=/build/headers/src/coreelec
[ -d /build/headers/src/libcec/src ] || { echo "no libcec source; run toolchain/fetch-headers.sh" >&2; exit 1; }
rm -rf "$CEC"; mkdir -p "$CEC"
cp -a /build/headers/src/libcec "$CEC/src"
CEC_PATCHES=""
for p in "$RECIPES"/packages/devel/libcec/patches/*.patch "$RECIPES"/projects/Amlogic-ce/patches/libcec/*.patch \
         $M/shell/libcec/patches/*.patch; do
  [ -e "$p" ] || continue
  patch -d "$CEC/src" -p1 -s --no-backup-if-mismatch < "$p"
  CEC_PATCHES="$CEC_PATCHES $(basename "$p")@$(sha256sum "$p" | cut -c1-12)"
  log "libcec: applied $(basename "$p")"
done
cmake -S "$CEC/src" -B "$CEC/build" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$M/toolchain/cmake/coreelec-aarch64.cmake -DMOONFIN_SYSROOT="$SYSROOT" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_SHARED_LINKER_FLAGS="-Wl,--allow-shlib-undefined" \
  -DDISABLE_CLIENT=ON -DDISABLE_STATIC=ON -DDISABLE_BUILDINFO=ON -DSKIP_PYTHON_WRAPPER=1 \
  -DHAVE_AOCEC_API=1 -DHAVE_LINUX_API=0 -DHAVE_IMX_API=0 -DHAVE_RPI_LIB=0 >/dev/null
cmake --build "$CEC/build" -j"$(nproc)" >/dev/null
LIBCEC=$(find "$CEC/build" -name 'libcec.so.8.*' -type f | head -1)
[ -n "$LIBCEC" ] || { echo "libcec was not built" >&2; exit 1; }

# 4. Configure. The plugins are compiled into the flutterpi module (patch 0004); libcec is linked (patch 0009) and
# looked for in flutter-pi's own folder at run time.
# --allow-shlib-undefined: libraries of the box name symbols of glibc 2.42 and later, which GNU ld does not resolve
# through the sysroot here; the box's glibc 2.44 provides them at run time.
PLUGINS="$M/shell/plugin/aml_player_plugin.c;$M/shell/plugin/input_plugin.c;$M/shell/plugin/cec_plugin.c"
rm -rf "$BLD"
cmake -S "$SRC" -B "$BLD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=$M/toolchain/cmake/coreelec-aarch64.cmake \
  -DMOONFIN_SYSROOT="$SYSROOT" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DBUILD_GSTREAMER_VIDEO_PLAYER_PLUGIN=OFF -DTRY_BUILD_GSTREAMER_VIDEO_PLAYER_PLUGIN=OFF \
  -DBUILD_GSTREAMER_AUDIO_PLAYER_PLUGIN=OFF -DTRY_BUILD_GSTREAMER_AUDIO_PLAYER_PLUGIN=OFF \
  -DBUILD_SENTRY_PLUGIN=OFF -DBUILD_CHARSET_CONVERTER_PLUGIN=OFF \
  -DENABLE_OPENGL=ON -DTRY_ENABLE_OPENGL=OFF \
  -DENABLE_VULKAN=OFF -DTRY_ENABLE_VULKAN=OFF \
  -DENABLE_SESSION_SWITCHING=OFF -DTRY_ENABLE_SESSION_SWITCHING=OFF \
  -DBUILD_TEXT_INPUT_PLUGIN=ON -DBUILD_RAW_KEYBOARD_PLUGIN=ON \
  -DFLUTTERPI_EXTRA_PLUGIN_SOURCES="$PLUGINS" \
  -DFLUTTERPI_EXTRA_INCLUDE_DIRS="$M/player/include;$M/shell/plugin" \
  -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON -DCMAKE_INSTALL_RPATH='$ORIGIN' \
  -DFLUTTERPI_EXTRA_LINK_LIBRARIES="-Wl,--allow-shlib-undefined;$LIBCEC"

# 5. Build and install.
cmake --build "$BLD" -j"$(nproc)"
mkdir -p "$OUT"
cp "$BLD/flutter-pi" "$OUT/flutter-pi"
cp "$LIBCEC" "$OUT/libcec.so.8"
cp "$M/shell/keymap/keymap.conf" "$OUT/keymap.conf"
# xkbcommon needs a Compose table or flutter-pi turns keyboard input off; the box has no X11 locale data.
printf '# empty: flutter-pi needs a compose table (XCOMPOSEFILE), the box has no X11 locale data\n' > "$OUT/Compose"
src_hash() { cat "$@" | sha256sum | cut -c1-12; }
{
  echo "flutter-pi      $FLUTTER_PI_URL $FLUTTER_PI_COMMIT"
  echo "patches        ${PATCHES:- none}"
  echo "libcec          $(basename "$LIBCEC")${CEC_PATCHES}"
  echo "plugins         $(for f in $M/shell/plugin/*.c; do printf '%s@%s ' "$(basename "$f")" "$(src_hash "$f")"; done)"
  echo "plugin-header   moonfin_shell.h@$(src_hash $M/shell/plugin/moonfin_shell.h)"
  echo "player-header   moonfin_aml.h@$(src_hash $M/player/include/moonfin_aml.h)"
  echo "keymap          keymap.conf@$(src_hash $M/shell/keymap/keymap.conf)"
  echo "sysroot-id      $want_id"
  echo "compiler        $(gcc --version | head -n1)"
  echo "sha256          $(sha256sum "$OUT/flutter-pi" | cut -d' ' -f1)"
  echo "needed          $(readelf -d "$OUT/flutter-pi" | awk '/NEEDED/{gsub(/[\[\]]/,"",$5); printf "%s ", $5}')"
  echo "glibc-max       $(objdump -T "$OUT/flutter-pi" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -n1)"
} > "$OUT/BUILD-INFO"
cat "$OUT/BUILD-INFO"
log "done: $OUT/flutter-pi"
