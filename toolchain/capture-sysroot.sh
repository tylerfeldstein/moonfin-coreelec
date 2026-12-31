#!/usr/bin/env bash
# Collect the libraries of the CoreELEC version Moonfin is built for, in
# build/sysroot. They come from the box itself over SSH (nothing is written
# there), or from a CoreELEC update file when one is named:
#
#   capture-sysroot.sh [CoreELEC-Amlogic-no.aarch64-*.tar]
#
# Plugins and data below /usr/lib stay out. Absolute links become relative
# ones, and libMali.so points at the build for the box's graphics chip, which
# CoreELEC picks at boot (libMali.valhall.g310.so on the S905X5).
# fetch-headers.sh adds the headers afterwards.
set -euo pipefail
. "$(cd "$(dirname "$0")/.." && pwd)/lib.sh"

sysroot=$ROOT/build/sysroot
[ ! -d "$ROOT/build/sysroot" ] || rm -rf "$ROOT/build/sysroot"
mkdir -p "$sysroot/usr/lib"
ln -s usr/lib "$sysroot/lib"

# libmali.so is a link to libMali.so; on a Mac the two names are one file.
list='find usr/lib \( -path usr/lib/kernel-overlays -o -path usr/lib/modules -o -path usr/lib/firmware
  -o -path usr/lib/kodi -o -path "usr/lib/python3*" -o -path usr/lib/gconv -o -path usr/lib/lirc
  -o -path usr/lib/xtables -o -path usr/lib/pulse -o -path usr/lib/mariadb -o -path usr/lib/engines-3
  -o -path usr/lib/ossl-modules \) -prune
  -o \( -name "*.so" -o -name "*.so.*" \) ! -path usr/lib/libmali.so -print | tar -cf - -T -'
list=$(echo "$list" | tr '\n' ' ')

if [ $# -gt 0 ]; then
  member=$(tar -tf "$1" | grep '/target/SYSTEM$')
  docker exec moonfin-build sh -c 'rm -rf /build/update && mkdir -p /build/update'
  tar -xOf "$1" "$member" | docker exec -i moonfin-build sh -c 'cat > /build/update/SYSTEM'
  docker exec moonfin-build sh -c 'cd /build/update && unsquashfs -q -n -d root SYSTEM usr/lib etc/os-release >/dev/null'
  docker exec moonfin-build sh -c "cd /build/update/root && $list" | tar -C "$sysroot" -xf -
  {
    docker exec moonfin-build cat /build/update/root/etc/os-release
    echo /usr/lib/libMali.valhall.g310.so
  } > "$sysroot/BOX-IDENTITY"
  # the kernel build starts from CoreELEC's own kernel image
  mkdir -p "$ROOT/build/stock"
  tar -xOf "$1" "${member%SYSTEM}KERNEL" > "$ROOT/build/stock/kernel.img"
  rm -f "$ROOT/build/stock/release"  # kernel/build.sh writes the new one
  docker exec moonfin-build rm -rf /build/update
else
  box "cd / && $list" | tar -C "$sysroot" -xf -
  box 'cat /etc/os-release; readlink /var/lib/libMali.so' > "$sysroot/BOX-IDENTITY"
fi
mali=$(tail -1 "$sysroot/BOX-IDENTITY")
[ -e "$sysroot$mali" ] || die "no $mali among the libraries"

find "$sysroot/usr/lib" -type l | while read -r l; do
  t=$(readlink "$l")
  case "$t" in /var/lib/libMali.so) t=$mali ;; /*) ;; *) continue ;; esac
  rel=$(python3 -c 'import os,sys; print(os.path.relpath(sys.argv[1], sys.argv[2]))' "$sysroot$t" "$(dirname "$l")")
  ln -sfn "$rel" "$l"
done
echo "libraries of $(sed -n 's/^PRETTY_NAME="\(.*\)"/\1/p' "$sysroot/BOX-IDENTITY"):" \
  "$(find "$sysroot/usr/lib" -type f | wc -l | tr -d ' ') files"
