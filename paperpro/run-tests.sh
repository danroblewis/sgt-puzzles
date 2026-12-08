#!/bin/sh
# Run the device build's test scripts (paperpro/tests/*.txt) in the arm64 SDK
# container, using the SDK sysroot's own loader and Qt: the same binary and
# libraries the tablet runs. Screenshots land in build-paperpro/shots/.
# Usage: paperpro/run-tests.sh [test-name ...]
set -eu
cd "$(dirname "$0")/.."
TESTS="${*:-$(cd paperpro/tests && ls *.txt | sed "s/\.txt$//" | tr "\n" " ")}"
docker run --rm --platform linux/arm64 -v rmpp-sdk:/opt/sdk -v "$PWD":/work -w /work rmweb-sdk bash -c '
  SYS=/opt/sdk/3.29/sysroots/cortexa53-crypto-remarkable-linux
  export QT_PLUGIN_PATH=$SYS/usr/lib/plugins PUZZLES_DIR=/work/paperpro QT_QPA_FONTDIR=/work/paperpro/fonts
  rc=0
  for t in '"$TESTS"'; do
    echo "== $t"
    $SYS/lib/ld-linux-aarch64.so.1 --library-path $SYS/lib:$SYS/usr/lib \
      build-paperpro/cmake/puzzles --script paperpro/tests/$t.txt --out build-paperpro/shots || rc=1
  done
  exit $rc
'
