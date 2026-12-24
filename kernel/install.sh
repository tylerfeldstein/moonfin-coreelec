#!/usr/bin/env bash
# Put the fixed kernel, modules and hciattach on the box, or CoreELEC's own back (docs/kernel.md).
#
#   ./moonfin kernel install | remove       both take effect at the next restart of the box
#
# On the box: /flash/kernel.img is replaced and CoreELEC's own stays beside it as /flash/kernel.stock, with a copy of
# everything replaced in /storage/moonfin-kernel/original. The modules go to /storage/moonfin-kernel/modules, where
# CoreELEC's own kernel-overlays-setup picks them up. hciattach goes to /storage/moonfin-kernel, and a systemd drop-in
# makes CoreELEC's Bluetooth service start that one. The system image (SYSTEM) is not touched.
#
# What runs on the box is quoted, with every path written out, so that no empty variable can reach an rm.
set -euo pipefail
. "$(cd "$(dirname "$0")/.." && pwd)/lib.sh"
here=$ROOT/kernel

have=$(box_release) || die "cannot reach the box ${BOX:-}"

if [ "${1:-}" = --remove ]; then
  box 'set -e
    o=/storage/moonfin-kernel/original
    [ -s $o/kernel.img ] || { echo "there is no saved kernel in $o" >&2; exit 1; }
    now=$(sed -n "s/^BUILD_ID=\"*\([0-9a-f]*\).*/\1/p" /etc/os-release)
    rm -f /storage/.cache/kernel-overlays/50-moonfin-decoder.conf
    rm -f /storage/.config/system.d/brcmfmac_sdio-firmware-aml.service.d/moonfin.conf
    rmdir /storage/.config/system.d/brcmfmac_sdio-firmware-aml.service.d 2>/dev/null || true
    if [ "$(cat $o/release)" != "$now" ]; then
      echo "CoreELEC was updated since, and brought its own kernel; only the modules and hciattach are taken out"
      exit 0
    fi
    mount -o remount,rw /flash
    trap "rm -f /flash/kernel.new; sync; mount -o remount,ro /flash" EXIT
    rm -f /flash/kernel.stock
    cp $o/kernel.img /flash/kernel.new
    sync
    mv /flash/kernel.new /flash/kernel.img
    cp $o/kernel.img.md5 $o/cfgload /flash/'
  echo "CoreELEC's own kernel is back; restart the box."
  exit
fi

K=$OUT/kernel
[ -s "$K/kernel.img" ] || die "nothing built yet: run ./moonfin kernel build"
[ "$have" = "$(cat "$K/release")" ] ||
  die "this kernel is for another CoreELEC than the box runs: run ./moonfin build and ./moonfin kernel build again"

tmp=$(mktemp -d)
trap 'rm -rf "${tmp:?}"' EXIT
# Save the originals once per CoreELEC version, and only if they are CoreELEC's own.
stock=$(md5 < "$K/kernel.stock")
box "stock=$stock"'
  o=/storage/moonfin-kernel/original
  now=$(sed -n "s/^BUILD_ID=\"*\([0-9a-f]*\).*/\1/p" /etc/os-release)
  sum() { md5sum < "$1" | cut -d" " -f1; }
  if [ "$(cat $o/release 2>/dev/null)" != "$now" ]; then
    [ "$(sum /flash/kernel.img)" = "$stock" ] || exit 1
    mkdir -p $o && cp /flash/kernel.img /flash/kernel.img.md5 /flash/cfgload $o/ && echo "$now" > $o/release
  fi
  [ "$(sum $o/kernel.img)" = "$stock" ]' ||
  die "the kernel on the box is not the one CoreELEC ${have:0:8} came with; nothing was changed"
box 'cat /storage/moonfin-kernel/original/cfgload' > "$tmp/cfgload.stock"
python3 "$here/tools/bootimg.py" --cfgload "$tmp/cfgload.stock" "$tmp/cfgload"
cp "$K/kernel.img" "$K/decoder_common.ko" "$K/amvdec_h265.ko" "$K/bluetooth.ko" "$K/hciattach" "$tmp/"
cp "$K/uname" "$tmp/uname"
(cd "$tmp" && sha256 kernel.img cfgload decoder_common.ko amvdec_h265.ko bluetooth.ko hciattach uname > SUMS)

box 'rm -rf /storage/moonfin-kernel/in; mkdir -p /storage/moonfin-kernel/in'
COPYFILE_DISABLE=1 tar $([ "$(uname)" != Darwin ] || echo --no-xattrs) -C "$tmp" -cf - \
  kernel.img cfgload decoder_common.ko amvdec_h265.ko bluetooth.ko hciattach uname SUMS |
  box 'tar xf - -C /storage/moonfin-kernel/in'
box 'set -e
  cd /storage/moonfin-kernel/in
  sha256sum -c SUMS >/dev/null
  v=$(cat uname)
  [ "$v" = "$(uname -r)" ] || { echo "the box runs kernel $(uname -r), this is $v" >&2; exit 1; }
  lib=/storage/moonfin-kernel/modules/lib/modules/$v
  d=/storage/.config/system.d/brcmfmac_sdio-firmware-aml.service.d
  mkdir -p $lib/media_modules-aml $lib/kernel/net/bluetooth /storage/.cache/kernel-overlays $d
  mount -o remount,rw /flash
  trap "rm -f /flash/kernel.new /flash/cfgload.new; sync; mount -o remount,ro /flash" EXIT
  cp /storage/moonfin-kernel/original/kernel.img /flash/kernel.stock
  cp kernel.img /flash/kernel.new
  cp cfgload /flash/cfgload.new
  sync
  [ "$(md5sum < kernel.img)" = "$(md5sum < /flash/kernel.new)" ] || { echo "the copy on /flash is damaged" >&2; exit 1; }
  mv decoder_common.ko amvdec_h265.ko $lib/media_modules-aml/
  mv bluetooth.ko $lib/kernel/net/bluetooth/
  chmod 755 hciattach
  mv hciattach /storage/moonfin-kernel/hciattach
  # the command of CoreELEC with only the program replaced
  u=/usr/lib/systemd/system/brcmfmac_sdio-firmware-aml.service
  { echo "[Service]"; echo "ExecStart="
    sed -n "s|^ExecStart=/usr/bin/hciattach |ExecStart=/storage/moonfin-kernel/hciattach |p" $u; } > $d/moonfin.conf
  grep -q "^ExecStart=/storage" $d/moonfin.conf || { rm $d/moonfin.conf; echo "CoreELEC starts Bluetooth in another way now; hciattach is not used" >&2; }
  echo /storage/moonfin-kernel/modules > /storage/.cache/kernel-overlays/50-moonfin-decoder.conf
  echo "$(md5sum < /flash/kernel.new | cut -d" " -f1)  target/KERNEL" > /flash/kernel.img.md5
  mv /flash/kernel.new /flash/kernel.img
  mv /flash/cfgload.new /flash/cfgload
  cd /
  rm -rf /storage/moonfin-kernel/in'
echo "The kernel with the fixes is in place; restart the box."
