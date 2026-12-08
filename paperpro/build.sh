#!/bin/sh
# Build the Paper Pro front end with the official reMarkable SDK (OS 3.29.1.0)
# in an arm64 Linux container, and lay out the AppLoad app in build-paperpro/app.
#   docker volume rmpp-sdk: the SDK installed under /opt/sdk/3.29
#   image rmweb-sdk: debian bookworm arm64 with cmake and ninja
# Usage: paperpro/build.sh   (from the repository root)
set -eu
cd "$(dirname "$0")/.."
docker run --rm --platform linux/arm64 -v rmpp-sdk:/opt/sdk -v "$PWD":/work -w /work rmweb-sdk bash -c '
  set -e
  . /opt/sdk/3.29/environment-setup-cortexa53-crypto-remarkable-linux
  cmake -S . -B build-paperpro/cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DPUZZLES_PAPERPRO=ON
  cmake --build build-paperpro/cmake -j"$(nproc)" --target puzzles
  $STRIP -o build-paperpro/puzzles build-paperpro/cmake/puzzles
'
sh paperpro/package.sh
