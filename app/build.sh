#!/usr/bin/env bash
# Build CoreELEC Moonfin: upstream Moonfin-Core at the versions.lock pin plus
# app/patches/*.patch, as a flutter-pi release bundle for aarch64-generic.
#
# Usage:  app/build.sh [--no-test]
#
#   1. Here: Moonfin-Core at the pin, fetched into build/moonfin-core and
#      copied to build/app-src with the series applied by git am (every patch
#      must apply cleanly or the build stops), and a copy of
#      shell/dart_plugins, which patch 0005 depends on by path.
#   2. In the moonfin-build container: a copy in /build/moonfin-app, flutter
#      pub get, the CoreELEC unit tests (test/coreelec, skipped with
#      --no-test), then flutterpi_tool build --arch=arm64 --cpu=generic --release.
#   3. The bundle goes to build/app-bundle with BUILD-INFO and SHA256SUMS.
#
# flutterpi_tool runs from a package cache of its own in the container, /build/pub-cache.
set -euo pipefail

FLUTTERPI_TOOL_VERSION=0.13.0
FLUTTERPI_TOOL_SHA256=e4a2ad3a55400e4abc749859fb199318559a94910a320c3171223d58d1dcbf10

if [ "${1:-}" != "--in-container" ]; then
  HERE=$(cd "$(dirname "$0")" && pwd)
  ROOT=$(cd "$HERE/.." && pwd)                      
  . "$ROOT/lib.sh"
  STATE=$OUT
  SRC=$STATE/moonfin-core
  read -r _ URL _ TAG PIN < <(grep '^moonfin-core ' "$ROOT/versions.lock")
  mkdir -p "$SRC"
  if ! git -C "$SRC" cat-file -e "$PIN^{commit}" 2>/dev/null; then
    echo "== fetch Moonfin $TAG"
    git init -q "$SRC"
    git -C "$SRC" fetch -q --depth 1 "$URL" "$PIN"
  fi
  git -C "$SRC" update-ref refs/heads/upstream "$PIN"

  APP_SRC=$STATE/app-src
  echo "== fresh app-src at $TAG $PIN"
  rm -rf "$APP_SRC"
  git clone -q --no-checkout --branch upstream "$SRC" "$APP_SRC"
  git -C "$APP_SRC" checkout -q -b coreelec "$PIN"
  shopt -s nullglob
  patches=("$HERE"/patches/*.patch)
  [ ${#patches[@]} -gt 0 ] || { echo "no patches in $HERE/patches" >&2; exit 1; }
  for p in "${patches[@]}"; do
    # Fixed identity and dates so the same series gives the same commits.
    GIT_COMMITTER_NAME=moonfin-coreelec GIT_COMMITTER_EMAIL=moonfin-coreelec@localhost \
    GIT_COMMITTER_DATE="2026-12-09T00:00:00Z" \
      git -C "$APP_SRC" am -q --committer-date-is-author-date "$p" \
      || { git -C "$APP_SRC" am --abort || true; echo "patch does not apply: $(basename "$p")" >&2; exit 1; }
    echo "applied $(basename "$p")"
  done
  {
    echo "moonfin_tag=$TAG"
    echo "moonfin_pin=$PIN"
    echo "app_src_head=$(git -C "$APP_SRC" rev-parse HEAD)"
    for p in "${patches[@]}"; do echo "patch=$(basename "$p") $(sha256 "$p" | cut -c1-16)"; done
  } > "$APP_SRC/.coreelec-series"
  # Patch 0005 depends by path on the shell's Dart packages at
  # ../coreelec-dart-plugins, so a clone of app-src resolves here too.
  PLUGINS=$ROOT/shell/dart_plugins
  for d in moonfin_coreelec_platform moonfin_shell; do
    [ -f "$PLUGINS/$d/pubspec.yaml" ] || { echo "no $PLUGINS/$d" >&2; exit 1; }
  done
  mkdir -p "$STATE/coreelec-dart-plugins"
  rsync -a --delete --exclude .dart_tool "$PLUGINS/" "$STATE/coreelec-dart-plugins/"
  echo "dart_plugins=$(cd "$PLUGINS" && find . -type f -not -path '*/.dart_tool/*' | LC_ALL=C sort | xargs cat | sha256 | cut -c1-16)" \
    >> "$APP_SRC/.coreelec-series"
  exec docker exec moonfin-build bash /repo/app/build.sh --in-container "${1:-}"
fi

# ---- in the container ----
RUN_TESTS=1
[ "${2:-}" = "--no-test" ] && RUN_TESTS=0
export FLUTTER_ROOT=/out/flutter/sdk/flutter
export PUB_CACHE=/build/pub-cache
export PATH=$FLUTTER_ROOT/bin:$PUB_CACHE/bin:$PATH
git config --global --add safe.directory '*'
flutter config --no-analytics >/dev/null 2>&1 || true

W=/build/moonfin-app
OUT=/out/app-bundle

if [ ! -f "$PUB_CACHE/hosted-hashes/pub.dev/flutterpi_tool-$FLUTTERPI_TOOL_VERSION.sha256" ]; then
  echo "== activate flutterpi_tool $FLUTTERPI_TOOL_VERSION"
  timeout 600 flutter pub global activate flutterpi_tool "$FLUTTERPI_TOOL_VERSION"
fi
got=$(cat "$PUB_CACHE/hosted-hashes/pub.dev/flutterpi_tool-$FLUTTERPI_TOOL_VERSION.sha256")
[ "$got" = "$FLUTTERPI_TOOL_SHA256" ] || { echo "flutterpi_tool archive $got, want $FLUTTERPI_TOOL_SHA256" >&2; exit 1; }

FP=/out/shell/flutter-pi
[ -x "$FP" ] || { echo "no $FP; run shell/build.sh first" >&2; exit 1; }

echo "== copy app-src to $W"
mkdir -p "$W"
rsync -a --delete --exclude .git --exclude build --exclude .dart_tool /out/app-src/ "$W/"
# The path dependencies of patch 0005 (../coreelec-dart-plugins from $W).
mkdir -p /build/coreelec-dart-plugins
rsync -a --delete --exclude .dart_tool /out/coreelec-dart-plugins/ /build/coreelec-dart-plugins/
cd "$W"

echo "== flutter --version"; flutter --version
echo "== pub get"; timeout 900 flutter pub get

if [ "$RUN_TESTS" = 1 ]; then
  echo "== flutter test test/coreelec"
  timeout 900 flutter test --no-pub test/coreelec
fi

echo "== flutterpi_tool build release (flutter-pi: ${FP:-ardera prebuilt})"
args=(build --arch=arm64 --cpu=generic --release)
[ -n "$FP" ] && args+=("--flutterpi-binary=$FP")
timeout 2400 flutterpi_tool "${args[@]}"

B=build/flutter-pi/aarch64-generic
[ -f "$B/app.so" ] || { echo "no $B/app.so" >&2; exit 1; }
rm -rf "$OUT" && mkdir -p "$OUT"
cp -a "$B/." "$OUT/"
{
  cat /out/app-src/.coreelec-series
  echo "flutter=$(flutter --version --machine 2>/dev/null | sed -n 's/.*"frameworkVersion": "\([^"]*\)".*/\1/p') engine=$(cat "$FLUTTER_ROOT/bin/internal/engine.version")"
  echo "flutterpi_tool=$FLUTTERPI_TOOL_VERSION $FLUTTERPI_TOOL_SHA256"
  if [ -n "$FP" ]; then
    echo "flutter-pi=$FP $(sha256sum "$FP" | cut -d' ' -f1)"
  else
    echo "flutter-pi=ardera prebuilt from flutterpi_tool (not ours)"
  fi
  echo "built=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$OUT/BUILD-INFO"
( cd "$OUT"; sha256sum app.so libflutter_engine.so icudtl.dat flutter-pi > SHA256SUMS )
echo "== bundle $OUT"; find "$OUT" -maxdepth 1 -type f -printf '%f %s\n' | sort
file "$OUT/app.so"
cat "$OUT/BUILD-INFO"
