#!/usr/bin/env bash
# Fetch the pinned Flutter SDK, and the Flutter engine that ardera/flutter-ci
# builds for flutter-pi, into build/flutter. Every archive is checked against
# the SHA-256 GitHub publishes for it; the SDK is a Git clone whose commit and
# engine version are checked.
set -euo pipefail

FLUTTER_VERSION=3.47.2
FLUTTER_COMMIT=d3b14c876900e553bc736ca19295fc09e3853e8e
ENGINE_COMMIT=a804b261645ef8c13eb3d5c44a5c2fb0340c5539
CI_BASE="https://github.com/ardera/flutter-ci/releases/download/engine/${ENGINE_COMMIT}"

# name  sha256 (from the GitHub release asset digest)
ASSETS=(
  "engine-aarch64-generic-release.tar.xz 5680fd714154aa88757e76bf9e5a020a871c1774542e0a54a54bbcef7b827406"
  "gen-snapshot-Linux-ARM64-aarch64-generic-release.tar.xz c72a96ff92a54c5050499679c1883ebfca69aabacf70bd6a4d75626d795081bc"
  "universal.tar.xz 956296d5e7857e6bc98e99640a10193b159f0620c634a390f4eb52be107f54af"
)

. "$(cd "$(dirname "$0")/../.." && pwd)/lib.sh"
DEST=$OUT/flutter

log() { printf '[fetch] %s\n' "$*"; }

mkdir -p "$DEST/downloads" "$DEST/engine" "$DEST/runtime" "$DEST/sdk"

# 1. Engine artifacts from ardera/flutter-ci.
for entry in "${ASSETS[@]}"; do
  name="${entry%% *}"; want="${entry##* }"
  file="$DEST/downloads/$name"
  if [ -f "$file" ] && [ "$(sha256 "$file" | cut -d" " -f1)" = "$want" ]; then
    log "have $name"
  else
    log "download $name"
    rm -f "$file.part"
    curl -fsSL --retry 3 --connect-timeout 20 -o "$file.part" "$CI_BASE/$name"
    got="$(sha256 "$file.part" | cut -d" " -f1)"
    if [ "$got" != "$want" ]; then
      echo "checksum mismatch for $name: got $got want $want" >&2
      rm -f "$file.part"; exit 1
    fi
    mv "$file.part" "$file"
  fi
  out="$DEST/engine/${name%.tar.xz}"
  rm -rf "$out"; mkdir -p "$out"
  tar -xJf "$file" -C "$out"
done

# 2. The flutter-pi runtime set: libflutter_engine.so.release and icudtl.dat.
so="$(find "$DEST/engine/engine-aarch64-generic-release" -name 'libflutter_engine.so' -type f | head -n1)"
[ -n "$so" ] || { echo "libflutter_engine.so missing in engine-aarch64-generic-release" >&2; exit 1; }
cp -f "$so" "$DEST/runtime/libflutter_engine.so.release"
icu="$(find "$DEST/engine" -name icudtl.dat -type f | head -n1)"
[ -n "$icu" ] || { echo "icudtl.dat not found in any flutter-ci archive" >&2; exit 1; }
cp -f "$icu" "$DEST/runtime/icudtl.dat"
gs="$(find "$DEST/engine/gen-snapshot-Linux-ARM64-aarch64-generic-release" -name 'gen_snapshot*' -type f | head -n1)"
[ -n "$gs" ] || { echo "gen_snapshot missing for release" >&2; exit 1; }
cp -f "$gs" "$DEST/runtime/gen_snapshot_linux_arm64_release"
chmod +x "$DEST/runtime/gen_snapshot_linux_arm64_release"
emb="$(find "$DEST/engine" -name flutter_embedder.h -type f | head -n1 || true)"
[ -n "$emb" ] && cp -f "$emb" "$DEST/runtime/flutter_embedder.h"

# 3. Flutter SDK at the tag (a git checkout: Flutter publishes no linux-arm64 SDK
#    archive; on first run the tool fetches dart-sdk-linux-arm64.zip for the engine).
SDK="$DEST/sdk/flutter"
if [ ! -d "$SDK/.git" ]; then
  log "clone flutter $FLUTTER_VERSION"
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$FLUTTER_VERSION" https://github.com/flutter/flutter.git "$SDK"
fi
head="$(git -C "$SDK" rev-parse HEAD)"
[ "$head" = "$FLUTTER_COMMIT" ] || { echo "flutter checkout is $head, want $FLUTTER_COMMIT" >&2; exit 1; }
ev="$(tr -d '[:space:]' < "$SDK/bin/internal/engine.version")"
[ "$ev" = "$ENGINE_COMMIT" ] || { echo "engine.version is $ev, want $ENGINE_COMMIT" >&2; exit 1; }

# 4. Manifest.
{
  echo "flutter        $FLUTTER_VERSION $FLUTTER_COMMIT"
  echo "engine         $ENGINE_COMMIT"
  echo "flutter-ci     engine/$ENGINE_COMMIT"
  for f in "$DEST"/downloads/*.tar.xz; do echo "download       $(basename "$f") $(sha256 "$f" | cut -d" " -f1)"; done
  for f in "$DEST"/runtime/*; do echo "runtime        $(basename "$f") $(sha256 "$f" | cut -d" " -f1)"; done
} > "$DEST/MANIFEST"
log "manifest: $DEST/MANIFEST"
