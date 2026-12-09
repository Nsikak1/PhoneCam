#!/usr/bin/env bash
# Show only PhoneCam's own log lines (hides the vendor camera HAL spam from other processes).
# Usage: tools/log.sh   (app must be running; set ANDROID_SERIAL=<id> if >1 device)
set -euo pipefail
PKG=ng.name.nsikak.phonecam
PID=$(adb shell pidof "$PKG" | tr -d '\r' | awk '{print $1}')
[ -n "$PID" ] || { echo "$PKG is not running"; exit 1; }
adb logcat --pid="$PID" -v time PhoneCam:I AndroidRuntime:E '*:S'
