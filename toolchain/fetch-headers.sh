#!/usr/bin/env bash
# Install into the sysroot the headers (and pkg-config files) that the box does
# not carry. CoreELEC's own package recipes say which source version belongs to
# each library: they are fetched from github.com/CoreELEC/CoreELEC at the
# BUILD_ID of the box, so this follows the CoreELEC version you run. Every
# archive is checked against the recipe's PKG_SHA256; LibreELEC's mirror stands
# in when the first address is down or serves another file. Three CoreELEC
# recipes carry no checksum; those are pinned by their Git commit.
#
# Runs in the build container after capture-sysroot.sh. The C library, kernel
# and C++ headers and the start files come from the container itself.
set -euo pipefail

if [ "${1:-}" != "--in-container" ]; then
  exec docker exec moonfin-build bash /repo/toolchain/fetch-headers.sh --in-container
fi

S=/out/sysroot
W=/build/headers
DL=$W/dl
SRC=$W/src
ST=$W/stage
[ -f $S/usr/lib/libc.so.6 ] || { echo "no box libraries in $S; run capture-sysroot.sh first" >&2; exit 1; }
CE_COMMIT=$(sed -n 's/^BUILD_ID="\{0,1\}\([0-9a-f]\{40\}\).*/\1/p' $S/BOX-IDENTITY)
[ -n "$CE_COMMIT" ] || { echo "no BUILD_ID in $S/BOX-IDENTITY" >&2; exit 1; }
MIRROR=https://sources.libreelec.tv/mirror

rm -rf "$SRC" "$ST"
mkdir -p "$DL" "$SRC" "$ST/usr/include" "$ST/usr/lib/pkgconfig"

declare -A RECIPE=(
  [ffmpeg]=packages/multimedia/ffmpeg [libdrm]=packages/graphics/libdrm
  [libinput]=packages/wayland/libinput [libxkbcommon]=packages/wayland/libxkbcommon
  [systemd]=packages/sysutils/systemd [libcec]=packages/devel/libcec
  [alsa-lib]=packages/audio/alsa-lib
  [libamcodec]=projects/Amlogic-ce/packages/multimedia/libamcodec
  [opengl-meson]=projects/Amlogic-ce/packages/opengl-meson
)
echo "== CoreELEC recipes at ${CE_COMMIT:0:8}"
RECIPES="$SRC/coreelec"
git init -q "$RECIPES"
git -C "$RECIPES" remote add origin https://github.com/CoreELEC/CoreELEC.git
git -C "$RECIPES" sparse-checkout set "${RECIPE[@]}" projects/Amlogic-ce/patches
git -C "$RECIPES" fetch -q --depth 1 --filter=blob:none origin "$CE_COMMIT"
git -C "$RECIPES" -c advice.detachedHead=false checkout -q "$CE_COMMIT"

field() { # name PKG_FIELD: its value in the recipe (the first one, for every project)
  local mk="$RECIPES/${RECIPE[$1]}/package.mk" v
  v="$(sed -n "s/^$2=\"\(.*\)\"\$/\1/p" "$mk" | head -1)"
  v="${v//\$\{PKG_NAME\}/$1}"
  case "$v" in *'${PKG_SOURCE_NAME}'*) v="${v//\$\{PKG_SOURCE_NAME\}/$(field "$1" PKG_SOURCE_NAME)}" ;; esac
  case "$v" in *'${PKG_VERSION}'*) v="${v//\$\{PKG_VERSION\}/$(field "$1" PKG_VERSION)}" ;; esac
  case "$v" in *'$'*) echo "cannot read $2 of $1: $v" >&2; exit 1 ;; esac
  printf '%s' "$v"
}
ver() { field "$1" PKG_VERSION; }

fetch() { # name -> extracts into $SRC/<name>
  local v url sum f u got
  v="$(ver "$1")"; url="$(field "$1" PKG_URL)"; sum="$(field "$1" PKG_SHA256)"
  url="${url/#http:/https:}"
  f="$DL/$1-$v-$(basename "$url")"
  # twice: GitLab makes its archives on demand, and the first answer can be a bad one
  for u in have "$url" "$url" "$MIRROR/$1/$(basename "$url")"; do
    [ "$u" = have ] || curl -fsSL --retry 2 --connect-timeout 20 --max-time 600 -o "$f" "$u" || { rm -f "$f"; continue; }
    [ -s "$f" ] || continue
    got="$(sha256sum "$f" | cut -d' ' -f1)"
    [ -z "$sum" ] || [ "$got" = "$sum" ] && break
    echo "  $u is not the file the recipe names"; rm -f "$f"
  done
  [ -s "$f" ] || { echo "could not fetch $1 $v" >&2; exit 1; }
  echo "fetched $1 $v sha256 $got$([ -n "$sum" ] || echo ' (the recipe has none)')"
  rm -rf "$SRC/$1"; mkdir -p "$SRC/$1"
  tar -xf "$f" -C "$SRC/$1" --strip-components=1
}

apply_patches() { # dir patch...
  local d="$1"; shift
  for p in "$@"; do [ -f "$p" ] || continue; echo "  patch ${p#$RECIPES/}"; patch -d "$d" -p1 -s --no-backup-if-mismatch < "$p"; done
}

pc() { # file name version libs [cflags] [requires]
  cat > "$ST/usr/lib/pkgconfig/$1.pc" <<EOF
prefix=/usr
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: $2
Description: $2 (headers for CoreELEC ${CE_COMMIT:0:8})
Version: $3
Requires: ${6:-}
Libs: -L\${libdir} $4
Cflags: -I\${includedir}${5:+ $5}
EOF
}

### C library, kernel UAPI and C++ headers, start files: from the container
# (glibc 2.41 headers, older than the box's 2.44, so every symbol they
# declare exists on the box; linking resolves against the box's libc.so.6).
echo "== container libc6-dev, linux-libc-dev, libstdc++-14-dev"
gccver="$(gcc -dumpversion)"
for pkg in libc6-dev linux-libc-dev "libstdc++-${gccver}-dev"; do
  dpkg -L "$pkg" | grep '^/usr/include/' | while read -r p; do [ -f "$p" ] && echo "${p#/}"; done
done | awk '!/^usr\/include\/[a-z0-9_]+-linux-[a-z0-9_]+\// || /^usr\/include\/aarch64-linux-gnu\//' \
  | sort -u | tar -C / -h -cf - -T - | tar -C "$ST" -xf -
# (-h: trixie's linux-libc-dev links its UAPI headers into /usr/lib/linux/uapi;
# copy the files. Other architectures' multiarch dirs are left out.)
for o in crt1.o Scrt1.o crti.o crtn.o rcrt1.o gcrt1.o libc_nonshared.a; do
  cp -a /usr/lib/aarch64-linux-gnu/$o "$ST/usr/lib/"
done
# GCC's own start files and libgcc, where clang looks for them in the sysroot.
mkdir -p "$ST/usr/lib/gcc/aarch64-linux-gnu/$gccver"
( cd /usr/lib/gcc/aarch64-linux-gnu/$gccver && cp -a crt*.o libgcc.a libgcc_eh.a libgcc_s.so "$ST/usr/lib/gcc/aarch64-linux-gnu/$gccver/" )
cat > "$ST/usr/lib/gcc/aarch64-linux-gnu/$gccver/libgcc_s.so" <<'EOF'
/* GNU ld script */
GROUP ( /usr/lib/libgcc_s.so.1 /usr/lib/gcc/aarch64-linux-gnu/14/libgcc.a )
EOF
sed -i "s|/14/|/$gccver/|" "$ST/usr/lib/gcc/aarch64-linux-gnu/$gccver/libgcc_s.so"

### libamcodec (proprietary binary + headers, sources.coreelec.org)
echo "== libamcodec"
fetch libamcodec
cp -a "$SRC/libamcodec/usr/include/." "$ST/usr/include/"
for l in "$SRC"/libamcodec/usr/lib/*.so*; do
  b="$(basename "$l")"
  if [ -f "$S/usr/lib/$b" ] && [ ! -L "$l" ]; then
    cmp -s "$l" "$S/usr/lib/$b" && echo "  $b identical to the box's" || echo "  WARNING: $b differs from the box's"
  fi
done
# libamcodec.so leaves its audio_* (libamadec) and amvideo_utils_* imports
# undefined, and the box has no library that defines them; Kodi dlopen()s it
# lazily. A direct link therefore needs --allow-shlib-undefined; the symbols
# stay unresolved: any libamcodec call that reaches one (its audio paths)
# ends the process with a symbol lookup error. Video-only use is fine.
pc libamcodec libamcodec "$(ver libamcodec)" "-lamcodec -Wl,--allow-shlib-undefined"

### opengl-meson: EGL, GLES2/3, KHR, GBM headers for libMali r44p0
echo "== opengl-meson"
fetch opengl-meson
om="$SRC/opengl-meson"
mkdir -p "$ST/usr/include/EGL"
cp -pr "$om/include/EGL" "$om/include/GLES2" "$om/include/GLES3" "$om/include/KHR" "$ST/usr/include/"
cp -pr "$om"/include/EGL_platform/platform_gbm/gbm/* "$ST/usr/include/"
cp -p "$om/include/EGL_platform/platform_gbm/eglplatform.h" "$ST/usr/include/EGL/"
for f in gbm/gbm.pc egl.pc glesv2.pc; do
  sed -e 's|^prefix=.*|prefix=/usr|' "$om/lib/pkgconfig/$f" > "$ST/usr/lib/pkgconfig/$(basename $f)"
done

### FFmpeg with the patches the recipe applies for Amlogic-ce
# (patches/*.patch, then PKG_PATCH_DIRS="postproc libreelec"; V4L2_SUPPORT is
# "no" for Amlogic-ce, so no v4l2 patch dirs).
echo "== ffmpeg"
fetch ffmpeg
fp="$RECIPES/packages/multimedia/ffmpeg/patches"
apply_patches "$SRC/ffmpeg" "$fp"/*.patch "$fp"/postproc/*.patch "$fp"/libreelec/*.patch
echo "$(ver ffmpeg)" > "$SRC/ffmpeg/RELEASE"
( cd "$SRC/ffmpeg" &&
  ./configure --prefix=/usr --disable-static --enable-shared --enable-gpl --enable-version3 \
    --disable-doc --disable-programs --disable-autodetect --enable-pic --disable-symver \
    > "$W/ffmpeg-configure.log" 2>&1 &&
  make -s install-headers DESTDIR="$ST" > "$W/ffmpeg-install.log" 2>&1 )
for d in "$SRC"/ffmpeg/lib*/; do
  n="$(basename "$d")"; [ -f "$d/$n.pc" ] && cp "$d/$n.pc" "$ST/usr/lib/pkgconfig/"
done

### libdrm (headers as its meson.build installs them)
echo "== libdrm"
fetch libdrm
mkdir -p "$ST/usr/include/libdrm"
cp -p "$SRC"/libdrm/{xf86drm.h,xf86drmMode.h,libsync.h} "$ST/usr/include/"
cp -p "$SRC"/libdrm/include/drm/*.h "$ST/usr/include/libdrm/"
pc libdrm libdrm "$(ver libdrm)" "-ldrm" "-I\${includedir}/libdrm"

### libinput
echo "== libinput"
fetch libinput
cp -p "$SRC/libinput/src/libinput.h" "$ST/usr/include/"
pc libinput libinput "$(ver libinput)" "-linput"

### libudev, and libsystemd for the shell, from systemd
echo "== libudev (systemd)"
fetch systemd
cp -p "$SRC/systemd/src/libudev/libudev.h" "$ST/usr/include/"
pc libudev libudev "$(ver systemd)" "-ludev"
mkdir -p "$ST/usr/include/systemd"
cp -p "$SRC"/systemd/src/systemd/_sd-common.h "$SRC"/systemd/src/systemd/sd-*.h "$ST/usr/include/systemd/"
pc libsystemd systemd "$(ver systemd)" "-lsystemd"

### libxkbcommon
echo "== libxkbcommon"
fetch libxkbcommon
mkdir -p "$ST/usr/include/xkbcommon"
cp -p "$SRC"/libxkbcommon/include/xkbcommon/*.h "$ST/usr/include/xkbcommon/"
pc xkbcommon xkbcommon "$(ver libxkbcommon)" "-lxkbcommon"

### libcec
echo "== libcec"
fetch libcec
mkdir -p "$ST/usr/include/libcec"
cp -p "$SRC"/libcec/include/*.h "$ST/usr/include/libcec/"
if [ -f "$SRC/libcec/include/version.h.in" ]; then
  IFS=. read -r M m p <<<"$(ver libcec)"
  sed -e "s/@LIBCEC_VERSION_MAJOR@/$M/g; s/@LIBCEC_VERSION_MINOR@/$m/g; s/@LIBCEC_VERSION_PATCH@/$p/g" \
    "$SRC/libcec/include/version.h.in" > "$ST/usr/include/libcec/version.h"
fi
pc libcec libcec "$(ver libcec)" "-lcec" "-I\${includedir}/libcec"

### alsa-lib with the recipe's and project's patches
echo "== alsa-lib"
fetch alsa-lib
apply_patches "$SRC/alsa-lib" "$RECIPES"/packages/audio/alsa-lib/patches/*.patch \
  "$RECIPES"/projects/Amlogic-ce/patches/alsa-lib/*.patch
( cd "$SRC/alsa-lib" &&
  ./configure --prefix=/usr --disable-python --disable-static > "$W/alsa-configure.log" 2>&1 &&
  make -s -C include install DESTDIR="$ST" > "$W/alsa-install.log" 2>&1 )
cp "$SRC/alsa-lib/utils/alsa.pc" "$ST/usr/lib/pkgconfig/alsa.pc"

### links the box lacks: CoreELEC's own sysroot links libgbm.so to libMali
ln -sfn libMali.so "$ST/usr/lib/libgbm.so"

### case check, then install into the sysroot
echo "== case check"
dups="$( (cd "$ST" && find . ; cd "$S" && find ./usr/lib -maxdepth 1) | sort -u | tr 'A-Z' 'a-z' | sort | uniq -d)"
if [ -n "$dups" ]; then
  echo "paths that differ only in case (dropped from the sysroot):"; echo "$dups"
  echo "$dups" | while read -r d; do
    (cd "$ST" && find . -ipath "$d" -print0 | xargs -0r rm -rf)
  done
fi
rm -rf "$S/usr/include" "$S/usr/lib/pkgconfig" "$S/usr/lib/gcc"
(cd "$ST" && tar -cf - .) | (cd "$S" && tar -xf -)
(cd "$ST" && find . -type f | sort) > "$S/FETCHED-FILES"
echo "installed $(wc -l < "$S/FETCHED-FILES") files into $S"

### version cross-check against the box's sonames
echo "== versions"
awk '/define LIBAVCODEC_VERSION_(MAJOR|MINOR|MICRO)/{printf "%s=%s ", $2, $3}' \
  "$S/usr/include/libavcodec/version.h" "$S/usr/include/libavcodec/version_major.h"; echo
awk '/define LIBAVFORMAT_VERSION_(MAJOR|MINOR|MICRO)/{printf "%s=%s ", $2, $3}' \
  "$S/usr/include/libavformat/version.h" "$S/usr/include/libavformat/version_major.h"; echo
ls "$S"/usr/lib/libavcodec.so.* "$S"/usr/lib/libavformat.so.* | xargs -n1 basename
grep -h 'define SND_LIB_VERSION_STR' "$S/usr/include/alsa/version.h"
grep -h 'define LIBCEC_VERSION_TO_UINT\|LIBCEC_VERSION_CURRENT' "$S/usr/include/libcec/version.h" | head -2
