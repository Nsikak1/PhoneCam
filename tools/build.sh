#!/usr/bin/env bash
# Build the debug APK.   Usage: tools/build.sh
set -euo pipefail
cd "$(dirname "$0")/.."
./gradlew --no-daemon assembleDebug
echo "APK: $(pwd)/app/build/outputs/apk/debug/PhoneCam-debug.apk"
