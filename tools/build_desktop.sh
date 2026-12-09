#!/usr/bin/env bash
# Build the Linux side (phonecamd).
# Needs: cmake, a C++17 compiler, pkg-config, libavcodec-dev libswscale-dev libavutil-dev
#   sudo apt install cmake g++ pkg-config libavcodec-dev libswscale-dev libavutil-dev
# Usage: tools/build_desktop.sh
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -S desktop -B desktop/build -DCMAKE_BUILD_TYPE=Release
cmake --build desktop/build -j"$(nproc)"
echo "built: $(pwd)/desktop/build/phonecamd"
