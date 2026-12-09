#!/usr/bin/env bash
# M0 acceptance check: grant camera, launch from the desktop, confirm the camera
# foreground service is running, and print the device report from logcat.
# Usage: tools/check_m0.sh   (set ANDROID_SERIAL=<id> if >1 device)
set -euo pipefail
PKG=ng.name.nsikak.phonecam
adb get-state >/dev/null
adb shell pm grant $PKG android.permission.CAMERA
adb logcat -c
adb shell am force-stop $PKG
adb shell input keyevent KEYCODE_WAKEUP
adb shell am start -n $PKG/.MainActivity
sleep 4
echo "== foreground service (expect isForeground=true) =="
adb shell dumpsys activity services $PKG | grep -E "ServiceRecord|isForeground|foregroundServiceType" || echo "no service found"
echo "== PhoneCam log =="
adb logcat -d -s PhoneCam:I PhoneCam:E AndroidRuntime:E | tail -60
