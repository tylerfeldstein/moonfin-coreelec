#!/usr/bin/env bash
# Put the built release on the box, or take Moonfin off again (./moonfin install, ./moonfin remove).
#
# Everything lives in /storage/moonfin: releases/<id> (this one and the one before), current (a link to the one in
# use) and data (settings and the sign-in to Jellyfin). Outside it there are five files: moonfin.service, the socket
# and service of the settings page, a mask that keeps Kodi from starting, and a logind setting that leaves the
# remote's power key to Moonfin.
#
# What runs on the box is quoted, with every path written out, so that no empty variable can reach an rm.
set -euo pipefail
. "$(cd "$(dirname "$0")/.." && pwd)/lib.sh"

if [ "${1:-}" = --remove ]; then
  box 'systemctl stop moonfin-web.socket moonfin-web.service moonfin.service
    systemctl disable moonfin-web.socket moonfin-web.service moonfin.service 2>/dev/null
    rm -f /storage/.config/system.d/moonfin.service
    rm -f /storage/.config/system.d/moonfin-web.socket /storage/.config/system.d/moonfin-web.service
    rm -f /storage/.config/system.d/kodi.service
    rm -f /storage/.config/logind.conf.d/10-moonfin-power-key.conf
    rm -rf /storage/moonfin/releases
    rm -f /storage/moonfin/current
    systemctl daemon-reload
    systemctl kill -s HUP systemd-logind
    sync
    systemctl start kodi.service'
  echo "Moonfin is off and Kodi is starting."
  echo "Settings and sign-in are still in /storage/moonfin/data; delete that folder to forget them."
  exit
fi

R=$OUT/release
[ -f "$R/SHA256SUMS" ] || die "nothing built yet: run ./moonfin build"
want=$(sed -n 's/^coreelec  *//p' "$R/BUILD-INFO")
have=$(box_release) || die "cannot reach the box ${BOX:-}"
[ "$have" = "$want" ] || die "this build is for CoreELEC ${want:0:8}, the box runs ${have:0:8}: run ./moonfin build again"
id=$(sha256 "$R/SHA256SUMS" | cut -c1-12)
[ ${#id} = 12 ] || die "cannot work out the release id"

box 'rm -rf /storage/moonfin/releases/.new && mkdir -p /storage/moonfin/releases/.new'
echo "copying $(du -sh "$R" | cut -f1) to the box"
COPYFILE_DISABLE=1 tar $([ "$(uname)" != Darwin ] || echo --no-xattrs) -C "$R" -cf - . |
  box 'tar -C /storage/moonfin/releases/.new -xf -'
box "id=$id"' && set -e
  cd /storage/moonfin/releases/.new
  sha256sum -c SHA256SUMS >/dev/null
  chown -R 0:0 .
  cd /storage/moonfin/releases
  if [ -d "$id" ]; then rm -rf /storage/moonfin/releases/.new; else mv .new "$id"; fi
  touch "$id"
  ln -sfn "releases/$id" /storage/moonfin/current.new
  mv -T /storage/moonfin/current.new /storage/moonfin/current
  mkdir -p /storage/.config/system.d /storage/.config/logind.conf.d
  cp /storage/moonfin/current/units/moonfin.service /storage/.config/system.d/
  cp /storage/moonfin/current/units/moonfin-web.socket /storage/.config/system.d/
  cp /storage/moonfin/current/units/moonfin-web.service /storage/.config/system.d/
  cp /storage/moonfin/current/units/10-moonfin-power-key.conf /storage/.config/logind.conf.d/
  ln -sfn /dev/null /storage/.config/system.d/kodi.service
  systemctl daemon-reload
  systemctl kill -s HUP systemd-logind
  systemctl enable moonfin.service moonfin-web.socket moonfin-web.service 2>/dev/null
  # keep this release and the one before it
  ls -t /storage/moonfin/releases | tail -n +3 | while read -r old; do
    case "$old" in ????????????) rm -rf "/storage/moonfin/releases/$old" ;; esac
  done
  sync
  systemctl stop kodi.service 2>/dev/null || true
  systemctl restart moonfin.service
  systemctl stop moonfin-web.service
  systemctl restart moonfin-web.socket || true'
sleep 8
box 'systemctl is-active --quiet moonfin.service' || die "Moonfin did not start; see ./moonfin log"
echo "Moonfin $(sed -n 's/^moonfin  *//p' "$R/BUILD-INFO") is running (release $id)."
if box 'systemctl is-active --quiet moonfin-web.socket'; then
  echo "The settings page is http://${BOX#*@}"
  case "$(box 'root() { sed -n "s/^root:\([^:]*\):.*/\1/p" "$1"; }
      now=$(root /etc/shadow)
      if [ "$now" = "$(root /usr/cache/shadow)" ]; then echo shipped
      elif [ ${#now} -lt 13 ] && [ ! -s /storage/moonfin/web-password ]; then echo none; fi')" in
    shipped) echo "The box still has the password that CoreELEC ships, and everybody knows that one."
             echo "Please change it on the page, under Services, SSH Password." ;;
    none) echo "It has no password yet, so nobody can sign in. Choose one with: ./moonfin password" ;;
  esac
else
  echo "The settings page did not start: something else on the box uses port 80."
fi
