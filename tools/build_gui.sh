#!/usr/bin/env bash
# Builds the Qt control panel -> gui/build/phonecam-gui  (needs Qt 6 Widgets+Network dev packages, cmake, ninja or make)
set -euo pipefail
cd "$(dirname "$0")/../gui"
if command -v ninja >/dev/null; then G="-G Ninja"; else G=""; fi
cmake -S . -B build $G -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build
echo "built: $PWD/build/phonecam-gui"
