#!/usr/bin/env bash
# M4 test with NO phone: fake phone with Wi-Fi style login. Checks pairing (wrong code rejected,
# right code accepted), refusal when unpaired, mDNS discovery, login, and adaptive bitrate (the
# fake phone stalls once; phonecamd must lower the bitrate and tell the phone).
# Needs ffmpeg + python3.   Usage: tools/test_m4.sh
set -uo pipefail
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
D=desktop/build/phonecamd
T=$(mktemp -d /tmp/phonecam-m4-XXXX)
P=27221; Q=27222
export PHONECAM_SOCK=$T/ctl.sock
python3 tools/fake_phone.py --port $P --auth --code 123456 --mdns $Q --stall-after 3 > "$T/phone.log" 2>&1 &
FP=$!
trap 'kill $FP 2>/dev/null; rm -rf "$T"' EXIT
sleep 1
ok=1
check() { if [ "$2" = 1 ]; then echo "  ok   $1"; else echo "  FAIL $1"; ok=0; fi; }

XDG_CONFIG_HOME=$T/cfg $D --wifi --wifi-host 127.0.0.1:$P --file "$T/o.yuyv" --size 320x180 --once > "$T/unpaired.log" 2>&1 &
UP=$!
sleep 4; kill $UP 2>/dev/null; wait $UP 2>/dev/null
grep -q "not paired yet" "$T/unpaired.log"; check "unpaired desktop is told to pair" $((! $?))

XDG_CONFIG_HOME=$T/cfg $D pair 127.0.0.1:$P 000000 > "$T/badpair.log" 2>&1
BAD=$?
check "wrong pairing code rejected" $([ $BAD -ne 0 ] && grep -q "wrong or expired" "$T/badpair.log" && echo 1 || echo 0)

XDG_CONFIG_HOME=$T/cfg $D pair 127.0.0.1:$P 123456 > "$T/pair.log" 2>&1
check "pairing with the right code" $([ $? -eq 0 ] && grep -q "^paired" "$T/pair.log" && echo 1 || echo 0)
check "secret stored with private permissions" $([ "$(stat -c %a $T/cfg/phonecam/pairs)" = 600 ] && echo 1 || echo 0)

XDG_CONFIG_HOME=$T/cfg timeout 40 $D --wifi --mdns-dest 127.0.0.1:$Q --file "$T/o.yuyv" --size 320x180 --once --max-frames 300 > "$T/wifi.log" 2>&1
check "mDNS discovery" $(grep -q 'found "FakePhone"' "$T/wifi.log" && echo 1 || echo 0)
check "login with the saved secret" $(grep -q "login ok" "$T/phone.log" && grep -q "^connected to" "$T/wifi.log" && echo 1 || echo 0)
FRAMES=$(( $(stat -c %s "$T/o.yuyv") / (320*180*2) ))
check "300 frames received over the login'd connection ($FRAMES written)" $([ "$FRAMES" -ge 300 ] && echo 1 || echo 0)
check "adaptive bitrate reacted to the stall" $(grep -q "\[abr\] congestion" "$T/wifi.log" && grep -q "set bitrate 2100 kbps" "$T/phone.log" && echo 1 || echo 0)
grep "\[abr\]" "$T/wifi.log" | head -3

XDG_CONFIG_HOME=$T/cfg2 $D --wifi --wifi-host 127.0.0.1:$P --file "$T/o2.yuyv" --once > "$T/other.log" 2>&1 &
OP=$!; sleep 4; kill $OP 2>/dev/null; wait $OP 2>/dev/null
check "a different desktop (no secret) is refused" $(grep -q "not paired yet" "$T/other.log" && echo 1 || echo 0)

if [ $ok = 1 ]; then echo PASS; else echo FAIL; tail -15 "$T/wifi.log"; exit 1; fi
