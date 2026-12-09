#!/usr/bin/env bash
# Build and install on the connected phone.  Usage: tools/install.sh   (set ANDROID_SERIAL=<id> if >1 device)
set -euo pipefail
cd "$(dirname "$0")/.."
tools/build.sh
adb install -r app/build/outputs/apk/debug/PhoneCam-debug.apk
