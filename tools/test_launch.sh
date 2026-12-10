#!/usr/bin/env bash
# No-phone test of "do not relaunch the app after I closed it" + pause/resume:
#  1. phone plugged in -> app launched once, streams, then the app "exits" (fake phone quits)
#  2. phone STILL plugged in -> daemon must NOT launch the app again
#  3. `ctl launch` -> launches again, streams
#  4. `ctl pause` -> stream ends, state=paused, nothing launched; `ctl resume` -> streams again, still no extra launch
set -uo pipefail
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
D=desktop/build/phonecamd
T=$(mktemp -d /tmp/phonecam-launch-XXXX)
export FAKE_ADB_SCRIPT=$T/script FAKE_ADB_STATE=$T/state FAKE_ADB_LOG=$T/adb.log PHONECAM_SOCK=$T/ctl.sock
export PATH="$PWD/tools/fake_adb:$PATH"
PORT=27231
printf 'plug FAKE1\nsleep 120\n' > "$T/script"
python3 tools/fake_phone.py --port $PORT --frames 60 --serve-once > "$T/phone1.log" 2>&1 &
$D --port $PORT --file "$T/o.yuyv" --size 320x180 > "$T/daemon.log" 2>&1 &
DP=$!
trap 'kill $DP 2>/dev/null; pkill -f fake_phone.py 2>/dev/null; pkill -f fake_adb.py 2>/dev/null; rm -rf "$T"' EXIT
ok=1
check() { if [ "$2" = 1 ]; then echo "  ok   $1"; else echo "  FAIL $1"; ok=0; fi; }
launches() { grep -c "am start" "$T/adb.log"; }

sleep 9
check "launched once and streamed, then the app exited" $([ "$(launches)" = 1 ] && grep -q "stream ended" "$T/daemon.log" && echo 1 || echo 0)
sleep 8
check "phone still plugged in, app closed: NOT launched again" $([ "$(launches)" = 1 ] && echo 1 || echo 0)
check "state says idle" $($D ctl state | grep -q "state=idle" && echo 1 || echo 0)

$D ctl launch > /dev/null
sleep 3
python3 tools/fake_phone.py --port $PORT > "$T/phone2.log" 2>&1 &   # the app "starts" a moment after am start
sleep 7
check "ctl launch launches again" $([ "$(launches)" = 2 ] && $D ctl state | grep -q "state=streaming" && echo 1 || echo 0)

$D ctl pause > /dev/null
sleep 3
check "pause: state=paused" $($D ctl state | grep -q "state=paused" && echo 1 || echo 0)
N=$(grep -c "^connected to" "$T/daemon.log"); sleep 3
check "pause: no new connections" $([ "$(grep -c '^connected to' "$T/daemon.log")" = "$N" ] && echo 1 || echo 0)
$D ctl resume > /dev/null
sleep 6
check "resume: streaming again, still only 2 launches" $([ "$(launches)" = 2 ] && $D ctl state | grep -q "state=streaming" && echo 1 || echo 0)
if [ $ok = 1 ]; then echo PASS; else echo FAIL; tail -20 "$T/daemon.log"; exit 1; fi
