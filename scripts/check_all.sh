#!/bin/sh
# Clean-builds and runs the full test suite in the three required configurations:
# Release, AddressSanitizer + UndefinedBehaviorSanitizer, and ThreadSanitizer.
# Usage: scripts/check_all.sh   (from anywhere)
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
jobs=$(sysctl -n hw.ncpu 2>/dev/null || nproc)

run() {  # name build_type sanitize
  dir="$root/build-$1"
  echo "=== $1 ==="
  rm -rf "$dir"
  cmake -S "$root" -B "$dir" -DCMAKE_BUILD_TYPE="$2" -DOB_SANITIZE="$3" > /dev/null
  cmake --build "$dir" -j "$jobs" > /dev/null
  ctest --test-dir "$dir" --output-on-failure
}

run release Release ""
run asan-ubsan RelWithDebInfo "address,undefined"
run tsan RelWithDebInfo "thread"
echo "ALL THREE CONFIGURATIONS PASSED"
