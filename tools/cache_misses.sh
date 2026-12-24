#!/usr/bin/env bash
# Cache misses per command during a burst, for the books in bench/cache_misses.cpp.
#
#   tools/cache_misses.sh hw    the CPU's own counters. Needs a Linux machine that exposes
#                               them (GitHub's ARM runners do), or a Mac with sudo.
#   tools/cache_misses.sh sim   simulated by Cachegrind (Linux). Repeatable on any machine.
#
# `sim` models 48 KB of L1 data cache and 2 MB of L2 with 64-byte lines, like a recent Intel
# server core. It has no prefetcher.
#
# Prints raw figures. tools/summarise.py subtracts the replay loop's own misses (`none`).
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-sim}
books="none stl-malloc stl-arena book-malloc book-plain-arena book"

if [[ $mode == hw ]]; then
  cmake -S . -B build >/dev/null
  cmake --build build --target cache_misses >/dev/null
  for depth in 1000 10000 30000 100000 300000; do
    for book in $books; do
      echo "burst $depth $book $(./build/cache_misses "$book" "$depth")"
    done
  done
  exit
fi

# Valgrind does not know the newest instructions, so build for a generic CPU.
cmake -S . -B build-sim -DLOB_NATIVE=OFF >/dev/null
cmake --build build-sim --target cache_misses >/dev/null

simulate() {
  valgrind --tool=cachegrind --cache-sim=yes --instr-at-start=no --D1=49152,12,64 \
    --LL=2097152,16,64 --cachegrind-out-file=/dev/null \
    ./build-sim/cache_misses "$2" "$1" 1000000 2>&1 | tr -d , |
    awk -v name="$1 $2" '/D1  misses/ { l1 = $4 } /LLd misses/ { l2 = $4 }
      END { printf "simulated %s L1 %.3f L2 %.3f\n", name, l1 / 1e6, l2 / 1e6 }'
}
export -f simulate
for depth in 1000 10000 30000 100000 300000; do
  for book in $books; do echo "$depth $book"; done
done | xargs -P "$(nproc)" -L1 bash -c 'simulate "$0" "$@"' | sort -k2,2n -k3,3
