#!/usr/bin/env bash
# Build CoreELEC's kernel, three of its modules and BlueZ's hciattach with the fixes in patches/ (docs/kernel.md).
#
#   ./moonfin kernel build
#
# For the CoreELEC version in build/sysroot, so ./moonfin build comes first. The sources, the patches CoreELEC adds
# itself and the configuration are the ones its recipes name at that version. The kernel image is CoreELEC's own with
# the kernel inside replaced: its header and first file system stay.
set -euo pipefail
. "$(cd "$(dirname "$0")/.." && pwd)/lib.sh"
here=$ROOT/kernel
C=moonfin-kernel

release=$(sed -n 's/^BUILD_ID="*\([0-9a-f]*\).*/\1/p' "$OUT/sysroot/BOX-IDENTITY" 2>/dev/null) || true
[ -n "$release" ] || die "run ./moonfin build first"

# CoreELEC's own kernel.img: from the update file, or from the box (the copy, once ours is installed)
if [ ! -s "$OUT/stock/kernel.img" ] || [ "$(cat "$OUT/stock/release" 2>/dev/null)" != "$release" ]; then
  if [ -s "$OUT/stock/kernel.img" ] && [ ! -e "$OUT/stock/release" ]; then
    : # just taken from an update file
  else
    [ "$(box_release)" = "$release" ] || die "the box runs another CoreELEC than the last ./moonfin build"
    mkdir -p "$OUT/stock"
    box 'k=/flash/kernel.img
      if [ -e /storage/.cache/kernel-overlays/50-moonfin-decoder.conf ]; then k=/flash/kernel.stock; fi
      cat $k' > "$OUT/stock/kernel.img"
  fi
  echo "$release" > "$OUT/stock/release"
fi

if ! docker inspect $C >/dev/null 2>&1; then
  echo "== container $C (Debian bookworm, clang 17)"
  docker run -d --name $C --platform linux/arm64 debian:bookworm sleep infinity >/dev/null
  docker exec $C bash -ec '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq git perl python3 make gcc g++ bc bison flex libelf-dev libssl-dev libdw-dev dwarves kmod \
      cpio rsync xz-utils lz4 lzop zlib1g-dev openssl file wget gnupg ca-certificates curl >/dev/null
    wget -qO- https://apt.llvm.org/llvm-snapshot.gpg.key | gpg --dearmor -o /usr/share/keyrings/llvm.gpg
    echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] http://apt.llvm.org/bookworm/ llvm-toolchain-bookworm-17 main" \
      > /etc/apt/sources.list.d/llvm17.list
    apt-get update -qq
    apt-get install -y -qq clang-17 lld-17 llvm-17 >/dev/null
    mkdir -p /opt/llvm /work
    for n in clang clang++ ld.lld llvm-ar llvm-nm llvm-objcopy llvm-objdump llvm-readelf llvm-strip; do
      ln -s "$(command -v $n-17)" /opt/llvm/$n; done'
fi
docker start $C >/dev/null
docker exec $C bash -c 'rm -rf /work/patches && mkdir -p /work/patches'
docker cp "$here/patches/." "$C:/work/patches/" >/dev/null 2>&1

docker exec -i -e RELEASE="$release" $C bash -euo pipefail <<'IN'
export PATH=/opt/llvm:$PATH
cd /work
get() { # folder, repository, commit
  [ "$(git -C "src/$1" rev-parse HEAD 2>/dev/null)" = "$3" ] && return
  echo "== $2 ${3:0:8}"
  mkdir -p "src/$1"; git -C "src/$1" init -q
  git -C "src/$1" fetch -q --depth 1 "https://github.com/CoreELEC/$2.git" "$3"
  git -C "src/$1" checkout -q -f --detach FETCH_HEAD
}
get coreelec CoreELEC "$RELEASE"
P=src/coreelec/projects/Amlogic-ce; Q=$P/packages/linux-drivers/amlogic
pin() { sed -n 's/^PKG_VERSION="\([0-9a-f]\{40\}\)"$/\1/p' "$1/package.mk" | head -1; }
LINUX=$(pin $P/packages/linux) DRIVERS=$(pin $Q/common_drivers) MEDIA=$(pin $Q/media_modules-aml)
get linux linux-amlogic "$LINUX"
get common_drivers common_drivers "$DRIVERS"
get media_modules media_modules-aml "$MEDIA"
get bl30 bl30 "$(pin $P/packages/linux-firmware/amlogic/bl30)"

make_() { make -s LLVM=1 ARCH=arm64 HOSTCC=gcc HOSTCXX=g++ -j"$(nproc)" "$@"; }
patch_() { # folder, patch
  patch -d "$1" -p1 --no-backup-if-mismatch -s < "$2" || { echo "$(basename "$2") does not fit this CoreELEC version" >&2; exit 1; }; }
K=/work/build/linux
stamp="$RELEASE $(cat patches/*.patch | sha256sum | cut -d' ' -f1)"
if [ "$(cat build/stamp 2>/dev/null)" != "$stamp" ]; then
  # First CoreELEC's kernel as it is, following its linux package: its symbol checksums are what ours must match.
  echo "== CoreELEC's kernel, unchanged"
  rm -rf /work/build; mkdir -p "$K/common_drivers"
  cp -a src/linux/. "$K/"; rm -rf "$K/.git"
  cp -a src/common_drivers/. "$K/common_drivers/"; rm -rf "$K/common_drivers/.git"
  mkdir -p "$K/.git/hooks" "$K/common_drivers/.git/hooks"
  touch "$K/.scmversion"; echo "$DRIVERS" > "$K/common_drivers/.scmversion"
  for p in $P/packages/linux/patches/*.patch $P/patches/linux/*.patch $P/devices/Amlogic-no/patches/linux/*.patch; do
    [ -f "$p" ] || continue; echo "CoreELEC's $(basename "$p")"; patch_ "$K" "$p"; done
  g=$K/common_drivers/drivers/bootloader/gpio_data.h
  {
    printf 'typedef struct bl30_gpio {\n    char *name;\n    uint32_t number;\n} bl30_gpio_t;\n\n'
    printf 'typedef struct bl30_gpios_soc {\n    enum meson_cpuid_type_e cpuid;\n    bl30_gpio_t gpio[256];\n} bl30_gpios_soc_t;\n\n'
    printf 'bl30_gpios_soc_t bl30_gpios[] = {\n'
    for d in src/bl30/src_ao/demos/amlogic/n200/include/* src/bl30/rtos_sdk/soc/riscv/*; do
      [ -e "$d/gpio-data.h" ] || continue
      soc=$(basename "$d"); soc=${soc^^}
      grep -q "MESON_CPU_MAJOR_ID_$soc" "$K/common_drivers/include/linux/amlogic/media/registers/cpu_version.h" || continue
      printf '  { MESON_CPU_MAJOR_ID_%s, {\n' "$soc"
      awk '/^#define\s*GPIO._/ { printf("    { \"%s\", %d },\n", $2, $3)}' "$d/gpio-data.h"
      printf '  }},\n'
    done
    printf '};\n'
  } > "$g"
  cd "$K"
  sed -e 's|^KBUILD_CFLAGS += $(call cc-option,-Wimplicit-fallthrough,).*||' \
      -e 's|^KBUILD_CFLAGS   := \(.*\)|KBUILD_CFLAGS   := -Wno-format -Wno-unused-function -Wno-misleading-indentation \1|' \
      -e 's|^KBUILD_LDFLAGS :=|KBUILD_LDFLAGS := $(call ld-option,--no-warn-rwx-segments)|' -i Makefile
  sed -i 's|-z norelro||' arch/arm64/Makefile
  sed 's|@DISTRONAME@|CoreELEC|g' "/work/$P/devices/Amlogic-no/linux/linux.aarch64.conf" > .config
  make_ olddefconfig
  make_ Image modules
  cp Module.symvers /work/build/symvers.stock
  cd /work
  # The fixes.
  for p in patches/linux-*.patch; do echo "fix: $(basename "$p")"; patch_ "$K" "$p"; done
  for p in patches/common_drivers-*.patch; do echo "fix: $(basename "$p")"; patch_ "$K/common_drivers" "$p"; done
  cp -a src/media_modules build/media_modules
  for p in $Q/media_modules-aml/patches/*.patch; do [ ! -f "$p" ] || patch_ build/media_modules "$p"; done
  for p in patches/media_modules-*.patch; do echo "fix: $(basename "$p")"; patch_ build/media_modules "$p"; done
  echo "$stamp" > build/stamp
fi
echo "== the kernel with the fixes"
cd "$K"
scripts/config -d AMLOGIC_LINUX_BT_SUPPORT_WAKEUP
make_ olddefconfig
make_ Image modules
# Every other module, and a Dolby Vision module, stays as it is: each exported symbol must keep its checksum.
cmp Module.symvers /work/build/symvers.stock || { echo "an exported symbol changed; not using this kernel" >&2; exit 1; }
v=(); for c in MPEG2_MULTI MPEG4_MULTI VC1 H264_MULTI H264_MVC H265 H266 VP9 MJPEG_MULTI AVS_MULTI AVS2 AVS3 AV1 \
  VP9_FB H265_FB AV1_FB AVS2_FB; do v+=("CONFIG_AMLOGIC_MEDIA_VDEC_$c=m"); done
make_ M=/work/build/media_modules/drivers "${v[@]}" CONFIG_AMLOGIC_HW_DEMUX=m modules
rm -rf /work/out; mkdir -p /work/out
lzop -9 < arch/arm64/boot/Image > /work/out/Image.lzo
cp net/bluetooth/bluetooth.ko /work/out/
for m in decoder_common amvdec_h265; do cp "$(find /work/build/media_modules -name $m.ko)" /work/out/; done
llvm-strip --strip-debug /work/out/*.ko
make -s kernelrelease ARCH=arm64 LLVM=1 > /work/out/uname

# hciattach, the program that starts the Bluetooth chip: CoreELEC's BlueZ with its patches, and ours.
echo "== hciattach"
cd /work
B=src/coreelec/packages/network/bluez
of() { sed -n "s/^$1=\"\(.*\)\"$/\1/p" $B/package.mk; }
v=$(of PKG_VERSION) f=build/bluez-$v.tar.xz
[ -s "$f" ] || curl -fsSL -o "$f" "https://www.kernel.org/pub/linux/bluetooth/bluez-$v.tar.xz"
echo "$(of PKG_SHA256)  $f" | sha256sum -c --quiet
rm -rf build/bluez; mkdir build/bluez; tar xf "$f" -C build/bluez --strip-components 1
for p in $B/patches/*.patch patches/bluez-*.patch; do patch_ build/bluez "$p"; done
cd build/bluez
gcc -O2 -w -DVERSION="\"$v\"" -I. -Ilib tools/hciattach.c tools/hciattach_*.c lib/bluetooth/bluetooth.c \
  lib/bluetooth/hci.c -o /work/out/hciattach
strip /work/out/hciattach
IN

mkdir -p "$OUT/kernel"
docker cp "$C:/work/out/." "$OUT/kernel/" >/dev/null 2>&1
echo "$release" > "$OUT/kernel/release"
python3 "$here/tools/bootimg.py" "$OUT/stock/kernel.img" "$OUT/kernel/Image.lzo" "$OUT/kernel/kernel.img"
cp "$OUT/stock/kernel.img" "$OUT/kernel/kernel.stock"
echo "the kernel for CoreELEC ${release:0:8} is in build/kernel; ./moonfin kernel install puts it on the box"
