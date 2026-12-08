#!/bin/sh
# Lay out the AppLoad app folder (build-paperpro/app/sgt-puzzles) and a tarball.
set -eu
cd "$(dirname "$0")/.."
A=build-paperpro/app/sgt-puzzles
rm -rf build-paperpro/app && mkdir -p "$A/fonts"
cp build-paperpro/puzzles "$A/puzzles"
cp paperpro/external.manifest.json paperpro/icon.png "$A/"
cp paperpro/fonts/*.ttf paperpro/fonts/LICENSE "$A/fonts/"
cp LICENCE "$A/LICENCE"
tar -C build-paperpro/app -czf build-paperpro/sgt-puzzles-paperpro.tar.gz sgt-puzzles
ls -l build-paperpro/sgt-puzzles-paperpro.tar.gz
