#!/usr/bin/env bash
# Builds dist/phonecam_<version>_<arch>.deb from this tree (daemon, GUI, systemd user service, desktop entry,
# v4l2loopback options, docs, and the APK if you have built it).
# Build it on the machine (or Ubuntu release) you install it on: the Depends line comes from the libraries
# the binaries are linked against here.
#
#   tools/build_deb.sh [--apk app/build/outputs/apk/debug/PhoneCam-debug.apk] [--version 0.6.0]
#   sudo apt install ./dist/phonecam_0.6.0_amd64.deb
set -euo pipefail
cd "$(dirname "$0")/.."
VERSION=0.6.0
APK=""
while [ $# -gt 0 ]; do
  case "$1" in
    --apk) APK="$2"; shift 2 ;;
    --version) VERSION="$2"; shift 2 ;;
    *) echo "unknown option $1"; exit 2 ;;
  esac
done
[ -z "$APK" ] && for c in app/build/outputs/apk/debug/PhoneCam-debug.apk app/build/outputs/apk/release/PhoneCam-release.apk; do
  [ -f "$c" ] && APK="$c" && break
done
ARCH=$(dpkg --print-architecture)

echo "== building (Release)"
cmake -S desktop -B desktop/build-deb -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build desktop/build-deb --target phonecamd -j"$(nproc)" 2>&1 | tail -1
cmake -S gui -B gui/build-deb -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build gui/build-deb -j"$(nproc)" 2>&1 | tail -1

ROOT=$(mktemp -d /tmp/phonecam-deb-XXXX)
trap 'rm -rf "$ROOT"' EXIT
install -Dm755 desktop/build-deb/phonecamd "$ROOT/usr/bin/phonecamd"
install -Dm755 gui/build-deb/phonecam-gui "$ROOT/usr/bin/phonecam-gui"
install -Dm644 packaging/phonecam.service "$ROOT/usr/lib/systemd/user/phonecam.service"
install -Dm644 packaging/phonecam.desktop "$ROOT/usr/share/applications/phonecam.desktop"
install -Dm644 packaging/modprobe-phonecam.conf "$ROOT/etc/modprobe.d/phonecam-v4l2loopback.conf"
echo v4l2loopback | install -Dm644 /dev/stdin "$ROOT/etc/modules-load.d/phonecam-v4l2loopback.conf"
install -Dm644 packaging/SECURE-BOOT.md "$ROOT/usr/share/doc/phonecam/SECURE-BOOT.md"
for d in M3-M5.md M6.md; do [ -f docs/$d ] && install -Dm644 docs/$d "$ROOT/usr/share/doc/phonecam/$d"; done
if [ -n "$APK" ] && [ -f "$APK" ]; then
  install -Dm644 "$APK" "$ROOT/usr/share/phonecam/phonecam.apk"
  echo "== APK included: $APK"
else
  echo "== no APK found: the package will not contain it (build the app, or pass --apk). phonecamd then needs --apk PATH."
fi
printf 'PhoneCam %s\nUse of this package is subject to the licence of the PhoneCam project.\n' "$VERSION" |
  install -Dm644 /dev/stdin "$ROOT/usr/share/doc/phonecam/copyright"
gzip -9n < <(printf 'phonecam (%s) unstable; urgency=low\n\n  * M6: audio, failover, picture controls, profiles, 1080p, low power, packaging.\n\n -- PhoneCam <nobody@invalid>  %s\n' \
  "$VERSION" "$(date -R)") | install -Dm644 /dev/stdin "$ROOT/usr/share/doc/phonecam/changelog.gz"

# Depends: the packages that own the shared libraries the binaries use.
LIBPKGS=$(for b in "$ROOT/usr/bin/phonecamd" "$ROOT/usr/bin/phonecam-gui"; do
    LDD=$(ldd "$b")
    # direct dependencies only (DT_NEEDED), mapped to the files ldd resolved them to
    readelf -d "$b" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | while read -r so; do
      echo "$LDD" | awk -v so="$so" '$1 == so && $3 ~ /^\// {print $3}'
    done
  done | sort -u | while read -r l; do readlink -f "$l"; done | sort -u | xargs -r dpkg-query -S 2>/dev/null |
  awk -F': ' '$2 ~ /^\// {sub(/:[a-z0-9]+$/, "", $1); if ($1 ~ /^[a-z0-9][a-z0-9+.-]+$/) print $1}' | sort -u | tr '\n' ',' | sed 's/,$//; s/,/, /g')
[ -n "$LIBPKGS" ] || { echo "could not work out the library dependencies (dpkg-query/ldd missing?)"; exit 1; }
DEPENDS="$LIBPKGS, v4l2loopback-dkms, android-tools-adb | adb, pulseaudio-utils"

SIZE=$(du -sk "$ROOT" | cut -f1)
mkdir -p "$ROOT/DEBIAN"
cat > "$ROOT/DEBIAN/control" <<CTL
Package: phonecam
Version: $VERSION
Section: video
Priority: optional
Architecture: $ARCH
Installed-Size: $SIZE
Depends: $DEPENDS
Recommends: pipewire-pulse | pulseaudio
Maintainer: PhoneCam <nobody@invalid>
Description: Android phone as a low-latency USB/Wi-Fi webcam and microphone
 phonecamd receives the stream from the PhoneCam Android app (USB through
 adb, or Wi-Fi), decodes it and feeds a v4l2loopback virtual webcam
 ("PhoneCam") and a virtual microphone ("PhoneCam Microphone").
 Includes a Qt control panel (phonecam-gui), a systemd user service
 (phonecam.service) and notes for DKMS / Secure Boot.
CTL
printf '/etc/modprobe.d/phonecam-v4l2loopback.conf\n/etc/modules-load.d/phonecam-v4l2loopback.conf\n' > "$ROOT/DEBIAN/conffiles"
cat > "$ROOT/DEBIAN/postinst" <<'SH'
#!/bin/sh
set -e
if [ "$1" = configure ]; then
  if ! lsmod | grep -q '^v4l2loopback'; then
    modprobe v4l2loopback 2>/dev/null || echo "phonecam: v4l2loopback could not be loaded yet (Secure Boot? see /usr/share/doc/phonecam/SECURE-BOOT.md)"
  fi
  echo "phonecam: start the control panel with 'phonecam-gui', or run the service: systemctl --user enable --now phonecam"
fi
exit 0
SH
chmod 755 "$ROOT/DEBIAN/postinst"
mkdir -p dist
OUT="dist/phonecam_${VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group --build "$ROOT" "$OUT" >/dev/null
echo "== built $OUT"
dpkg-deb -I "$OUT" | sed -n '1,14p'
