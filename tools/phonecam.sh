#!/usr/bin/env bash
# Run the desktop side: wait for the phone, launch the app, stream into /dev/video10.
# Extra arguments go to phonecamd (e.g. --serial ID, --size 640x480, --no-launch).
# Usage: tools/phonecam.sh [phonecamd options]
set -euo pipefail
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
exec desktop/build/phonecamd "$@"
