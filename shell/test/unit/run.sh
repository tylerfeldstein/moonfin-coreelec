#!/usr/bin/env bash
# Builds and runs the shell's unit tests in the moonfin-build container (no box, no display):
#   test_aml_player   shell/plugin/aml_player_plugin.c against the stub libmoonfin_aml
#   test_input_cec    shell/plugin/input_plugin.c + cec_plugin.c with the key map, the remote's keys and CEC key
#                     sequences
# Both link flutter-pi's own platformchannel.c (and moonfin_key_hook.c) from the patched tree shell/build.sh leaves
# in /build/shell/flutter-pi, compiled with the same flags and sysroot as the shell, plus AddressSanitizer and
# UBSan. Run shell/build.sh first.
#
# Usage:  shell/test/unit/run.sh
# Logs: build/test/unit/.
set -euo pipefail
if [ "${1:-}" != "--in-container" ]; then
  exec docker exec moonfin-build bash /repo/shell/test/unit/run.sh --in-container
fi
M=/repo
U=$M/shell/test/unit
FP=/build/shell/flutter-pi
SR=/build/shell/sysroot
B=/build/t2-unit
OUT=/out/test/unit
[ -f "$FP/src/moonfin_key_hook.c" ] || { echo "no patched flutter-pi in $FP; run shell/build.sh first" >&2; exit 1; }
rm -rf "$B" && mkdir -p "$B" "$OUT"

CFLAGS=(--sysroot="$SR" -I"$FP/third_party/flutter_embedder_header/include" -I"$FP/src" -I/build/shell/build
        -I"$M/player/include" -I"$M/shell/plugin" -isystem "$SR/usr/include/libdrm"
        -O1 -g -Wall -Wextra -Wno-sign-compare -Wno-unused-parameter -fno-omit-frame-pointer
        -fsanitize=address,undefined -fno-sanitize-recover=undefined -pthread)

echo "== stub libmoonfin_aml (host build of shell/test/stub_player)"
gcc --sysroot="$SR" -I"$M/player/include" -isystem "$SR/usr/include/libdrm" -O2 -g -Wall -Wextra -fPIC -shared \
  -fvisibility=hidden -pthread -o "$B/libmoonfin_aml.so" "$M/shell/test/stub_player/stub_player.c" -ldrm

echo "== test_aml_player"
gcc "${CFLAGS[@]}" -o "$B/test_aml_player" "$U/test_aml_player.c" "$U/fakes.c" \
  "$M/shell/plugin/aml_player_plugin.c" "$FP/src/platformchannel.c" -ldl -lm

echo "== test_input_cec"
gcc "${CFLAGS[@]}" -o "$B/test_input_cec" "$U/test_input_cec.c" "$U/fakes.c" \
  "$M/shell/plugin/input_plugin.c" "$M/shell/plugin/cec_plugin.c" "$FP/src/moonfin_key_hook.c" \
  "$FP/src/platformchannel.c" -ldl -lm

export ASAN_OPTIONS=detect_leaks=1:abort_on_error=0
rc=0
{
  echo "# test_aml_player $(date -u +%FT%TZ) shell/plugin/aml_player_plugin.c@$(sha256sum $M/shell/plugin/aml_player_plugin.c | cut -c1-12)"
  "$B/test_aml_player" "$B/libmoonfin_aml.so" "$OUT/stub-player.log" 2>"$OUT/test_aml_player.stderr"
} > "$OUT/test_aml_player.log" || rc=1
cat "$OUT/test_aml_player.log"
{
  echo "# test_input_cec $(date -u +%FT%TZ) input_plugin.c@$(sha256sum $M/shell/plugin/input_plugin.c | cut -c1-12)" \
       "cec_plugin.c@$(sha256sum $M/shell/plugin/cec_plugin.c | cut -c1-12) keymap.conf@$(sha256sum $M/shell/keymap/keymap.conf | cut -c1-12)"
  "$B/test_input_cec" "$U/expected_keys.tsv" "$M/shell/keymap/keymap.conf" \
    "$OUT/keylog.jsonl" "$B" 2>"$OUT/test_input_cec.stderr"
} > "$OUT/test_input_cec.log" || rc=1
cat "$OUT/test_input_cec.log"
grep -E "ERROR: (AddressSanitizer|LeakSanitizer)|runtime error" "$OUT"/*.stderr && rc=1 || true
echo "== unit tests: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
