#!/usr/bin/env bash
# Dry run of shell/input/moonfin-input.sh in the container with stub systemctl/udevadm and a fake sysfs: checks the
# order of the commands and the rule file. Runs with busybox sh semantics where available (dash otherwise).
set -euo pipefail
if [ "${1:-}" != "--in-container" ]; then
  exec docker exec moonfin-build bash /repo/shell/test/input_script_test.sh --in-container
fi
T=$(mktemp -d /build/t2-input.XXXX)
mkdir -p "$T/bin" "$T/sys/class/input/event3/device" "$T/sys/class/input/event4/device" "$T/rules"
echo "UR02 Keyboard" > "$T/sys/class/input/event3/device/name"
echo "meson-ir" > "$T/sys/class/input/event4/device/name"
for c in systemctl udevadm; do
  printf '#!/bin/sh\necho "%s $*" >> %s/calls\n[ "$1" = is-active ] && echo inactive\nexit 0\n' "$c" "$T" > "$T/bin/$c"
  chmod +x "$T/bin/$c"
done
SH=$(command -v busybox >/dev/null && echo "busybox sh" || echo dash)
export PATH="$T/bin:$PATH" MOONFIN_INPUT_RULES_DIR="$T/rules" MOONFIN_INPUT_SYSFS="$T/sys"
$SH /repo/shell/input/moonfin-input.sh start
cmp "$T/rules/99-moonfin-meson-ir.rules" /repo/shell/input/99-moonfin-meson-ir.rules
$SH /repo/shell/input/moonfin-input.sh stop
[ ! -e "$T/rules/99-moonfin-meson-ir.rules" ]
cat > "$T/want" <<W
systemctl mask --runtime eventlircd
systemctl stop eventlircd
udevadm control --reload
udevadm trigger --action=add --sysname-match=event4
udevadm settle -t 10
systemctl is-active eventlircd
udevadm control --reload
udevadm trigger --action=add --sysname-match=event4
udevadm settle -t 10
systemctl unmask --runtime eventlircd
systemctl start eventlircd
systemctl is-active eventlircd
W
diff -u "$T/want" "$T/calls"
echo "input script dry run ($SH): PASS"
rm -rf "$T"
