#!/usr/bin/env bash
# Glass-to-glass latency: the phone films a millisecond clock on this PC's screen, and the webcam
# picture of that clock is shown next to the real clock. Latency = real clock - clock in the picture.
#   1. run  tools/phonecam.sh  in another terminal (phone streaming)
#   2. run  tools/latency_test.sh
#   3. point the phone at the clock window, put the two windows side by side
#   4. take several screenshots (or phone photos) and subtract the two readings; use the median
# The PC screen adds ~8-16 ms (refresh) and the phone's exposure ~10-30 ms: compare USB vs Wi-Fi vs
# Camera1 vs Camera2 using the same setup, the absolute number is a little pessimistic.
set -euo pipefail
cd "$(dirname "$0")/.."
echo "opening the clock page and a low-latency viewer of /dev/video10 (close the viewer with q)"
(xdg-open "file://$PWD/tools/latency_clock.html" >/dev/null 2>&1 || chromium --app="file://$PWD/tools/latency_clock.html" >/dev/null 2>&1 || true) &
exec ffplay -fflags nobuffer -flags low_delay -framedrop -window_title "PhoneCam picture" /dev/video10
