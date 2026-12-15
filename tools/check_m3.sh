#!/usr/bin/env bash
# Runs every no-phone test: desktop decode, M3 (plug/unplug x10, camera switch), M4 (pairing, mDNS, ABR).
set -euo pipefail
cd "$(dirname "$0")/.."
tools/build_desktop.sh >/dev/null
tools/test_desktop.sh | tail -1
tools/test_m3.sh | tail -1
tools/test_m4.sh | tail -1
tools/test_launch.sh | tail -1
desktop/build/convtest | tail -1
tools/test_m6.sh | tail -1
[ -x gui/build/phonecam-gui ] && tools/test_gui.sh | tail -1
