#!/usr/bin/env bash
# Test the desktop side with NO phone and NO virtual camera: a fake phone streams an ffmpeg
# test pattern, phonecamd decodes it into a file, and we check the frame count.
# Needs ffmpeg + python3.   Usage: tools/test_desktop.sh
set -euo pipefail
cd "$(dirname "$0")/.."
[ -x desktop/build/phonecamd ] || tools/build_desktop.sh
OUT=$(mktemp /tmp/phonecam-test-XXXX.yuyv)
python3 tools/fake_phone.py --port 27199 --size 1280x720 --fps 30 >/dev/null &
FP=$!
trap 'kill $FP 2>/dev/null || true; rm -f "$OUT"' EXIT
sleep 1
desktop/build/phonecamd --host 127.0.0.1 --port 27199 --file "$OUT" --size 640x360 --once --max-frames 60 2>&1 | tail -4
BYTES=$(stat -c %s "$OUT")
FRAMES=$((BYTES / (640 * 360 * 2)))
echo "frames written (incl. 2 idle frames): $FRAMES"
[ "$FRAMES" -ge 60 ] && echo "PASS" || { echo "FAIL"; exit 1; }
