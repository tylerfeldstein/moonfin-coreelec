#!/bin/sh
# Moonfin: IR input for flutter-pi on CoreELEC. Run as root before flutter-pi starts and after it stops
# (moonfin.service: ExecStartPre=moonfin-input.sh start, ExecStopPost=moonfin-input.sh stop).
#
#   start   mask eventlircd for this boot only (--runtime) and stop it, install 99-moonfin-meson-ir.rules in
#           /run/udev/rules.d, replay udev "add" for meson-ir. libinput in flutter-pi then opens meson-ir.
#   stop    remove the rule, replay "add" (meson-ir is hidden from libinput again), unmask and start eventlircd.
#   status  print the state.
#
# Why this and not lircd: flutter-pi reads evdev through libinput and has no lirc client;
# lircd/eventlircd would add a socket client to the shell, a second key path and eventlircd's evmap renaming of keys.
# With libinput the IR keys arrive exactly as the Bluetooth ones do (same evdev codes) and go
# through the same key map. eventlircd must not run meanwhile: it would hold an exclusive grab (EVIOCGRAB) on meson-ir.
# Masked, because a udev "add" for meson-ir could start it again (CoreELEC's rules may pull it in). The mask is
# --runtime (in /run): a reboot or a crash before "stop" never leaves Kodi without IR after the next boot.
#
# Environment (for tests): MOONFIN_INPUT_RULES_DIR (default /run/udev/rules.d), MOONFIN_INPUT_SYSFS (default /sys).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
RULE_SRC="$HERE/99-moonfin-meson-ir.rules"
RULES_DIR=${MOONFIN_INPUT_RULES_DIR:-/run/udev/rules.d}
RULE="$RULES_DIR/99-moonfin-meson-ir.rules"
SYSFS=${MOONFIN_INPUT_SYSFS:-/sys}

# The event node names of meson-ir (event4 on the AM9 Pro; looked up, not assumed).
ir_events() {
  for d in "$SYSFS"/class/input/event*; do
    [ -r "$d/device/name" ] || continue
    [ "$(cat "$d/device/name")" = "meson-ir" ] && basename "$d"
  done
}

replay_add() {
  udevadm control --reload
  for ev in $(ir_events); do
    udevadm trigger --action=add --sysname-match="$ev"
  done
  udevadm settle -t 10
}

case "${1:-}" in
  start)
    systemctl mask --runtime eventlircd >/dev/null 2>&1
    systemctl stop eventlircd
    mkdir -p "$RULES_DIR"
    cp "$RULE_SRC" "$RULE.tmp" && mv "$RULE.tmp" "$RULE"
    replay_add
    echo "moonfin-input: started (eventlircd $(systemctl is-active eventlircd), rule $RULE, meson-ir $(ir_events))"
    ;;
  stop)
    rm -f "$RULE"
    replay_add
    systemctl unmask --runtime eventlircd >/dev/null 2>&1
    systemctl start eventlircd
    echo "moonfin-input: stopped (eventlircd $(systemctl is-active eventlircd))"
    ;;
  status)
    echo "eventlircd: $(systemctl is-active eventlircd) $(systemctl is-enabled eventlircd 2>/dev/null)"
    echo "rule: $([ -e "$RULE" ] && echo "$RULE" || echo none)"
    for ev in $(ir_events); do
      echo "$ev: $(udevadm info "/dev/input/$ev" 2>/dev/null | grep -E 'LIBINPUT_IGNORE_DEVICE|eventlircd_' | tr '\n' ' ')"
    done
    ;;
  *)
    echo "usage: $0 start|stop|status" >&2
    exit 2
    ;;
esac
