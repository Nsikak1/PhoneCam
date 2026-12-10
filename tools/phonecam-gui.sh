#!/usr/bin/env bash
# Starts the control panel (builds phonecamd and the GUI first if needed).
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
[ -x gui/build/phonecam-gui ] || tools/build_gui.sh
exec gui/build/phonecam-gui "$@"
