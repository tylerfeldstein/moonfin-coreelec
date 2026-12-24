# Shared by the scripts: where things are, and how to reach the box (box.conf).
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
OUT=$ROOT/build
[ ! -f "$ROOT/box.conf" ] || . "$ROOT/box.conf"

die() { echo "$*" >&2; exit 1; }

box() { # run a command on the box
  [ -n "${BOX:-}" ] || die "no box: copy box.conf.example to box.conf and set BOX"
  ssh ${SSH_KEY:+-i "$SSH_KEY"} -o BatchMode=yes -o ConnectTimeout=10 "$BOX" "$@"
}

# The CoreELEC commit the box's system was built from.
box_release() { box 'sed -n "s/^BUILD_ID=\"*\([0-9a-f]*\).*/\1/p" /etc/os-release'; }

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi; }

md5() { if command -v md5sum >/dev/null; then md5sum | cut -d' ' -f1; else command md5 -q; fi; } # of what it is fed
