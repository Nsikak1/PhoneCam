#!/usr/bin/env bash
# One-time setup of the virtual webcam (v4l2loopback) on Ubuntu/Debian.
# Creates /dev/video10 named "PhoneCam" that Chrome, Firefox, Zoom, OBS etc. can use,
# and makes it load at every boot.
# Usage: sudo tools/setup_virtual_cam.sh
set -euo pipefail
[ "$(id -u)" -eq 0 ] || { echo "run with sudo:  sudo $0"; exit 1; }

apt-get install -y v4l2loopback-dkms v4l2loopback-utils

cat > /etc/modprobe.d/phonecam-v4l2loopback.conf <<'CONF'
options v4l2loopback devices=1 video_nr=10 card_label="PhoneCam" exclusive_caps=1 max_buffers=2
CONF
echo v4l2loopback > /etc/modules-load.d/phonecam-v4l2loopback.conf

modprobe -r v4l2loopback 2>/dev/null || true
if ! modprobe v4l2loopback; then
  echo
  echo "modprobe failed. If Secure Boot is on, the DKMS module must be signed:"
  echo "  the install asked you for a MOK password; reboot, choose 'Enroll MOK', enter it."
  echo "  check with:  mokutil --sb-state"
  exit 1
fi
ls -l /dev/video10
echo "ok: /dev/video10 is ready (camera name: PhoneCam)"
