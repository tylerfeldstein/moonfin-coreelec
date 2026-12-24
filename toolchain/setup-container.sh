#!/usr/bin/env bash
# Create the container every build runs in: Debian trixie on ARM64, whose C
# library (2.41) is older than CoreELEC's, so what it builds runs on the box.
#
#   this folder  -> /repo  read-only
#   build/       -> /out   what the builds leave behind
#
# Build trees stay in the container, under /build: the Mac's file system does
# not tell upper from lower case. Running this again starts from scratch.
set -euo pipefail

name=moonfin-build
image=debian:trixie
src="$(cd "$(dirname "$0")/.." && pwd)"
state="$src/build"
mkdir -p "$state"

docker rm -f "$name" >/dev/null 2>&1 || true
docker pull -q --platform linux/arm64 "$image" >/dev/null
docker run -d --name "$name" --platform linux/arm64 \
  -v "$src:/repo:ro" \
  -v "$state:/out" \
  "$image" sleep infinity >/dev/null

docker exec "$name" bash -c '
  set -e
  export DEBIAN_FRONTEND=noninteractive
  apt-get update -qq
  apt-get install -y -qq --no-install-recommends \
    build-essential gcc g++ clang lld llvm cmake ninja-build meson pkg-config \
    git curl ca-certificates xz-utils bzip2 file patch python3 rsync unzip squashfs-tools ffmpeg libdrm2 \
    autoconf automake libtool >/dev/null
  mkdir -p /build
  . /etc/os-release; echo "$PRETTY_NAME $(uname -m)"
  ldd --version | head -1
  gcc --version | head -1
  clang --version | head -1
  cmake --version | head -1
'
echo "container $name ready"
