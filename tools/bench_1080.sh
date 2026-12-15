#!/usr/bin/env bash
# 720p vs 1080p: fps, delay, bitrate and PHONE HEAT over time. Run with the phone streaming (USB for a clean
# comparison) and phonecamd started with the biggest output size you want to test, e.g.
#   phonecamd --size 1920x1080
# Usage: tools/bench_1080.sh [-d SECONDS per resolution (default 300)] [-i SAMPLE SECONDS (10)]
#                            [-r "720 1080"] [-s ADB_SERIAL] [-o out.csv]
# The phone's battery temperature (dumpsys battery) is the heat figure. Charging heats the battery too, so for
# a fair heat test compare both resolutions in the same charging state (unplugged = Wi-Fi, or charge-limited).
# For glass-to-glass latency at each resolution run tools/latency_test.sh after `phonecamd ctl res N`.
set -uo pipefail
cd "$(dirname "$0")/.."
D=${PHONECAMD:-desktop/build/phonecamd}
DUR=300; INT=10; RES="720 1080"; SER=""; OUT="bench_$(date +%Y%m%d_%H%M%S).csv"
while getopts "d:i:r:s:o:" o; do
  case $o in d) DUR=$OPTARG;; i) INT=$OPTARG;; r) RES=$OPTARG;; s) SER=$OPTARG;; o) OUT=$OPTARG;; *) exit 2;; esac
done
ADB=(adb); [ -n "$SER" ] && ADB=(adb -s "$SER")
$D ctl state | grep -q "state=streaming" || { echo "no phone is streaming: start phonecamd and the phone first"; exit 1; }
battery() { "${ADB[@]}" shell dumpsys battery 2>/dev/null | tr -d '\r'; }
echo "res,t_s,fps,mbit,delay_ms,size,temp_c,battery_pct,charging" > "$OUT"
for r in $RES; do
  echo "== ${r}p: switching, settling 20 s"
  $D ctl res "$r" >/dev/null; $D ctl power normal >/dev/null 2>&1; sleep 20
  t0=$(date +%s)
  while [ $(( $(date +%s) - t0 )) -lt "$DUR" ]; do
    S=$($D ctl state); B=$(battery)
    get() { echo "$S" | tr ' ' '\n' | sed -n "s/^$1=//p"; }
    temp=$(echo "$B" | awk '/temperature/ {printf "%.1f", $2/10}')
    lvl=$(echo "$B" | awk '/level/ {print $2}')
    chg=$(echo "$B" | awk '/(AC|USB|Wireless) powered/ && $NF=="true" {c=1} END {print c+0}')
    echo "$r,$(( $(date +%s) - t0 )),$(get fps),$(get mbit),$(get delay),$(get size),$temp,$lvl,$chg" >> "$OUT"
    sleep "$INT"
  done
done
echo; echo "== summary ($OUT)"
python3 - "$OUT" <<'PY'
import csv, sys, statistics as st
rows = list(csv.DictReader(open(sys.argv[1])))
def f(x):
    try: return float(x)
    except: return None
print(f"{'res':>5} {'fps avg':>8} {'fps min':>8} {'delay avg':>10} {'delay max':>10} {'Mbit/s':>7} {'temp start':>10} {'temp end':>9} {'temp max':>9} {'batt drop':>9}")
for res in dict.fromkeys(r['res'] for r in rows):
    g = [r for r in rows if r['res'] == res]
    fps = [v for v in (f(r['fps']) for r in g) if v is not None]
    dl = [v for v in (f(r['delay_ms']) for r in g) if v is not None]
    mb = [v for v in (f(r['mbit']) for r in g) if v is not None]
    tp = [v for v in (f(r['temp_c']) for r in g) if v is not None]
    bt = [v for v in (f(r['battery_pct']) for r in g) if v is not None]
    n = lambda l, fn, fmt="%.1f": (fmt % fn(l)) if l else "-"
    print(f"{res+'p':>5} {n(fps, st.mean):>8} {n(fps, min):>8} {n(dl, st.mean, '%.0f'):>10} {n(dl, max, '%.0f'):>10} {n(mb, st.mean, '%.2f'):>7} "
          f"{(('%.1f' % tp[0]) if tp else '-'):>10} {(('%.1f' % tp[-1]) if tp else '-'):>9} {n(tp, max):>9} {(('%d' % (bt[0]-bt[-1])) if bt else '-'):>9}")
PY
echo "(delay = arrival time above the best seen, not glass-to-glass; use tools/latency_test.sh for that)"
