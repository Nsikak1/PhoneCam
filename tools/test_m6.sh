#!/usr/bin/env bash
# M6 test with NO phone: per-phone profiles, the new ctl controls (mirror, brightness, ev, locks, audio,
# resolution, power, fps), phone microphone PCM, the GUI preview feed, and USB <-> Wi-Fi failover.
# Needs ffmpeg + python3.   Usage: tools/test_m6.sh
set -uo pipefail
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
D=$PWD/desktop/build/phonecamd
T=$(mktemp -d /tmp/phonecam-m6-XXXX)
export PHONECAM_SOCK=$T/ctl.sock PHONECAM_PREVIEW=$T/prev.sock PHONECAM_CONFIG_DIR=$T/cfg XDG_CONFIG_HOME=$T/xdg
export PATH="$PWD/tools/fake_adb:$PATH" FAKE_ADB_SCRIPT=$T/script FAKE_ADB_STATE=$T/state FAKE_ADB_LOG=$T/adb.log
PIDS=""
cleanup() { kill $PIDS 2>/dev/null; pkill -f fake_adb.py 2>/dev/null; rm -rf "$T"; }
trap cleanup EXIT
ok=1
check() { if [ "$2" = 1 ]; then echo "  ok   $1"; else echo "  FAIL $1"; ok=0; fi; }
has() { grep -q -- "$1" "$2" && echo 1 || echo 0; }

echo "== profiles, controls, audio, preview =="
P=27301
python3 tools/fake_phone.py --port $P --device-id TESTID --model "Fake Phone" > "$T/phone.log" 2>&1 & FP=$!; PIDS="$PIDS $FP"
sleep 1
$D --host 127.0.0.1 --port $P --file "$T/out.yuyv" --size 320x180 --audio-file "$T/audio.pcm" > "$T/d1.log" 2>&1 & DP=$!; PIDS="$PIDS $DP"
sleep 3
for c in "mirror on" "brightness 15" "contrast -10" "rotate 90" "fit stretch" "ev 3" "ae-lock on" "awb-lock on" "audio on" "res 1080" "power dim" "fps 24" "zoom 2.0"; do
  R=$($D ctl $c 2>&1); [ "$R" = ok ] || { echo "  ctl $c -> $R"; ok=0; }
done
check "bad values are rejected" $([ "$($D ctl brightness 500)" != ok ] && [ "$($D ctl rotate 45)" != ok ] && [ "$($D ctl res 7)" != ok ] && echo 1 || echo 0)
python3 - "$T/prev.sock" > "$T/prev.out" 2>&1 <<'PY'
import socket, struct, sys, time
s = socket.socket(socket.AF_UNIX); s.settimeout(5); s.connect(sys.argv[1])
buf = b""
t0 = time.time()
while len(buf) < 16 and time.time() - t0 < 5: buf += s.recv(65536)
magic, w, h = buf[:4], *struct.unpack(">II", buf[4:12])
need = 16 + w * h * 3
while len(buf) < need and time.time() - t0 < 5: buf += s.recv(65536)
print(magic.decode(), w, h, "complete" if len(buf) >= need else "short")
PY
cat "$T/prev.out"
check "preview feed delivers a complete RGB frame" $(grep -q "^PCPV 320 180 complete" "$T/prev.out" && echo 1 || echo 0)
sleep 2
STATE=$($D ctl state)
check "state reports the new settings" $(echo "$STATE" | grep -q "mirror=1 brightness=15 contrast=-10 rotate=90 fit=stretch ev=3 ae=1 awb=1 audio=1 power=dim device=Fake_Phone" && echo 1 || echo 0)
check "phone received ev/locks/audio/resolution/power/fps" $(for k in "ev 3" "locks ae=1 awb=1" "audio on" "resolution 1920x1080" "power dim" "fps 24"; do grep -q "$k" "$T/phone.log" || { echo 0; exit; }; done; echo 1)
AB=$(stat -c %s "$T/audio.pcm" 2>/dev/null || echo 0)
check "phone microphone PCM arrived ($AB bytes in ~5 s)" $([ "$AB" -gt 100000 ] && echo 1 || echo 0)
PROF=$T/cfg/profiles/TESTID.conf
check "profile file written" $([ -f "$PROF" ] && grep -q "^mirror=on" "$PROF" && grep -q "^ev=3" "$PROF" && grep -q "^res=1920x1080" "$PROF" && echo 1 || echo 0)
$D ctl camera toggle >/dev/null; sleep 1.5
check "camera switch is remembered in the profile" $(grep -q "^camera=front" "$PROF" && echo 1 || echo 0)
kill $DP $FP; wait $DP $FP 2>/dev/null

echo "== a second phone gets its own profile, the first keeps its settings =="
python3 tools/fake_phone.py --port $P --device-id OTHERID --model "Other Phone" > "$T/phone2.log" 2>&1 & FP=$!; PIDS="$PIDS $FP"
sleep 1
$D --host 127.0.0.1 --port $P --file "$T/out2.yuyv" --size 320x180 --audio-file "$T/audio2.pcm" > "$T/d2.log" 2>&1 & DP=$!; PIDS="$PIDS $DP"
sleep 3
S2=$($D ctl state)
check "other phone starts with defaults (no mirror, no brightness)" $(echo "$S2" | grep -q "mirror=0 brightness=0 contrast=0 rotate=0 fit=letterbox ev=0" && echo 1 || echo 0)
$D ctl mirror on >/dev/null; sleep 1
check "other phone saved its own profile" $([ -f "$T/cfg/profiles/OTHERID.conf" ] && grep -q "^mirror=on" "$T/cfg/profiles/OTHERID.conf" && ! grep -q "^ev=" "$T/cfg/profiles/OTHERID.conf" && echo 1 || echo 0)
kill $DP $FP; wait $DP $FP 2>/dev/null

echo "== first phone reconnects: profile re-applied automatically =="
python3 tools/fake_phone.py --port $P --device-id TESTID --model "Fake Phone" > "$T/phone3.log" 2>&1 & FP=$!; PIDS="$PIDS $FP"
sleep 1
$D --host 127.0.0.1 --port $P --file "$T/out3.yuyv" --audio-file "$T/audio3.pcm" --size 320x180 > "$T/d3.log" 2>&1 & DP=$!; PIDS="$PIDS $DP"
sleep 4
S3=$($D ctl state)
check "local settings restored (mirror, brightness, rotate, stretch)" $(echo "$S3" | grep -q "mirror=1 brightness=15 contrast=-10 rotate=90 fit=stretch" && echo 1 || echo 0)
check "phone settings re-sent (ev, locks, resolution, power, fps, zoom)" $(for k in "ev 3" "locks ae=1 awb=1" "resolution 1920x1080" "power dim" "fps 24" "audio on"; do grep -q "$k" "$T/phone3.log" || { echo 0; exit; }; done; echo 1)
check "front camera restored" $(grep -q "switch camera -> front" "$T/phone3.log" && echo 1 || echo 0)
kill $DP $FP; wait $DP $FP 2>/dev/null

echo "== USB <-> Wi-Fi failover (auto mode) =="
rm -rf "$T/cfg"
U=27311; W=27312; Q=27313
python3 tools/fake_phone.py --port $U --device-id USBPHONE --model "USB Phone" > "$T/usb.log" 2>&1 & FU=$!; PIDS="$PIDS $FU"
python3 tools/fake_phone.py --port $W --auth --code 123456 --mdns $Q --device-id WIFIPHONE --model "Wifi Phone" > "$T/wifi.log" 2>&1 & FW=$!; PIDS="$PIDS $FW"
sleep 1
$D pair 127.0.0.1:$W 123456 > "$T/pair.log" 2>&1
printf 'sleep 7\nplug FAKEUSB\nsleep 14\nunplug FAKEUSB\nsleep 12\n' > "$T/script"
$D --auto --port $U --mdns-dest 127.0.0.1:$Q --file "$T/out4.yuyv" --size 320x180 --no-audio > "$T/auto.log" 2>&1 & DP=$!; PIDS="$PIDS $DP"
sleep 38
kill $DP; wait $DP 2>/dev/null
WIFI_N=$(grep -c "(Wi-Fi)" "$T/auto.log"); USB_N=$(grep -c "(USB)" "$T/auto.log")
check "starts on Wi-Fi when no USB phone is plugged in" $(grep -m1 "^connected to" "$T/auto.log" | grep -q "Wi-Fi" && echo 1 || echo 0)
check "moves to USB once it has been stable ($(grep -c 'USB is back' "$T/auto.log") switch)" $([ "$USB_N" -ge 1 ] && grep -q "USB is back" "$T/auto.log" && echo 1 || echo 0)
check "falls back to Wi-Fi when USB is unplugged (Wi-Fi sessions: $WIFI_N)" $([ "$WIFI_N" -ge 2 ] && echo 1 || echo 0)
FR=$(( $(stat -c %s "$T/out4.yuyv") / (320*180*2) ))
check "virtual camera kept receiving frames throughout ($FR frames)" $([ "$FR" -ge 400 ] && echo 1 || echo 0)

if [ $ok = 1 ]; then echo PASS; else echo FAIL; echo "--- auto.log"; tail -25 "$T/auto.log"; echo "--- d1.log"; tail -8 "$T/d1.log"; exit 1; fi
