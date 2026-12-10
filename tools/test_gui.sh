#!/usr/bin/env bash
# Headless smoke test of the GUI (Qt "offscreen"): it starts the service against a fake phone, sees
# state=streaming, pauses, resumes, checks the log screen has daemon output, stops the service.
set -uo pipefail
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
[ -x gui/build/phonecam-gui ] || tools/build_gui.sh
T=$(mktemp -d /tmp/phonecam-gui-XXXX)
export PHONECAM_SOCK=$T/ctl.sock HOME=$T XDG_CONFIG_HOME=$T/cfg QT_QPA_PLATFORM=offscreen
export PHONECAM_GUI_EXTRA_ARGS="--host 127.0.0.1 --port 27241 --file $T/o.yuyv --size 320x180"
python3 tools/fake_phone.py --port 27241 > "$T/phone.log" 2>&1 &
FP=$!
trap 'kill $FP 2>/dev/null; rm -rf "$T"' EXIT
timeout 60 gui/build/phonecam-gui --selftest 2>&1 | grep -E "SELFTEST|error" 
exit ${PIPESTATUS[0]}
