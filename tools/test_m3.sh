#!/usr/bin/env bash
# M3 test with NO phone: a fake adb plugs/unplugs a phone 10 times while phonecamd keeps running;
# a fake phone serves the stream. Also switches the camera from the desktop with `phonecamd ctl`.
# Checks: stream comes up every time without restarting the daemon, ctl camera works.
# Needs ffmpeg + python3.   Usage: tools/test_m3.sh
set -uo pipefail
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
T=$(mktemp -d /tmp/phonecam-m3-XXXX)
export FAKE_ADB_SCRIPT=$T/script FAKE_ADB_STATE=$T/state FAKE_ADB_LOG=$T/adb.log PHONECAM_SOCK=$T/ctl.sock
export PATH="$PWD/tools/fake_adb:$PATH"
PORT=27211
for i in 1 2 3 4 5 6 7 8 9 10; do printf 'plug FAKE%s\nsleep 3\nunplug FAKE%s\nsleep 1\n' "$i" "$i"; done > "$T/script"
python3 tools/fake_phone.py --port $PORT > "$T/phone.log" 2>&1 &
FP=$!
desktop/build/phonecamd --port $PORT --file "$T/out.yuyv" --size 320x180 --camera back --api camera2 > "$T/daemon.log" 2>&1 &
DP=$!
trap 'kill $FP $DP 2>/dev/null; pkill -f fake_adb.py 2>/dev/null; rm -rf "$T"' EXIT
sleep 6   # first plug happens at once; by now the first stream is live
CTL=$(desktop/build/phonecamd ctl camera toggle 2>&1)
sleep 1
STATUS=$(desktop/build/phonecamd ctl status 2>&1)
wait_for=$(( 10 * 4 + 6 ))
sleep $wait_for
READY=$(grep -c "app launched, connecting" "$T/daemon.log")
CONN=$(grep -c "^connected to" "$T/daemon.log")
ENDED=$(grep -c "stream ended" "$T/daemon.log")
FRONT=$(grep -c "front camera" "$T/daemon.log")
LAUNCH=$(grep -c "am start.*--es camera back --es api camera2\|am start.*--es api camera2 --es camera back" "$T/adb.log")
echo "ctl camera toggle -> $CTL"
echo "ctl status        -> $STATUS"
echo "phone ready: $READY  connections: $CONN  streams ended: $ENDED  front-camera INFO seen: $FRONT  am start with extras: $LAUNCH"
ok=1
[ "$READY" -ge 10 ] || ok=0
[ "$CONN" -ge 10 ] || ok=0
[ "$ENDED" -ge 10 ] || ok=0
[ "$FRONT" -ge 1 ] || ok=0
[ "$LAUNCH" -ge 10 ] || ok=0
[ "$CTL" = "ok" ] || ok=0
if [ $ok = 1 ]; then echo PASS; else echo FAIL; tail -30 "$T/daemon.log"; exit 1; fi
