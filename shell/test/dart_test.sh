#!/usr/bin/env bash
# Runs the Dart tests of shell/dart_plugins (moonfin_shell, moonfin_coreelec_platform) with `flutter test` in the
# moonfin-build container, on copies under /build (the source tree stays clean). Logs: /out/test/dart/dart-test-<package>.log
set -euo pipefail
if [ "${1:-}" != "--in-container" ]; then
  exec docker exec moonfin-build bash /repo/shell/test/dart_test.sh --in-container
fi
SDK=/out/flutter/sdk/flutter
export PUB_CACHE=/build/pub-cache
export PATH=$SDK/bin:$PATH
export FLUTTER_SUPPRESS_ANALYTICS=true
B=/build/t2-dart-test
OUT=/out/test/dart
rm -rf "$B" && mkdir -p "$B" "$OUT"
cp -a /repo/shell/dart_plugins/. "$B/"
rc=0
for pkg in moonfin_shell moonfin_coreelec_platform; do
  echo "== $pkg"
  ( cd "$B/$pkg" && flutter pub get >/dev/null && flutter analyze --no-pub && flutter test --no-pub -r expanded ) \
    > "$OUT/dart-test-$pkg.log" 2>&1 || rc=1
  tail -5 "$OUT/dart-test-$pkg.log"
done
echo "== dart tests: $([ $rc = 0 ] && echo PASS || echo FAIL)"
exit $rc
