#!/usr/bin/env bash
# Phone-side check for M1: launch the app from the PC, forward the port, and show a few
# seconds of the stream header, then the app's own log. Needs the app installed.
# Usage: tools/check_m1.sh   (set ANDROID_SERIAL=<id> if >1 device)
set -euo pipefail
PKG=ng.name.nsikak.phonecam
PORT=27183
adb get-state >/dev/null
adb shell pm grant $PKG android.permission.CAMERA
adb logcat -c
adb shell input keyevent KEYCODE_WAKEUP
adb shell am start -n $PKG/.MainActivity "$@"
sleep 3
adb forward tcp:$PORT localabstract:phonecam
echo "== first bytes of the stream (should start with 5043 = 'PC') =="
python3 - <<PY
import socket, struct
s = socket.create_connection(("127.0.0.1", $PORT), timeout=5)
s.settimeout(5)
hdr = b""
while len(hdr) < 16:
    c = s.recv(16 - len(hdr))
    if not c: raise SystemExit("connection closed: is the app running and the camera open?")
    hdr += c
magic, t, f, pts, n = struct.unpack(">2sBBqI", hdr)
print("magic", magic, "type", t, "flags", f, "pts_us", pts, "len", n)
PY
echo "== PhoneCam log =="
adb logcat -d -s PhoneCam:I PhoneCam:W PhoneCam:E AndroidRuntime:E | tail -40
