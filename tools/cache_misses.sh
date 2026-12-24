#!/usr/bin/env bash
# Cache misses per command during a burst, for the three books in bench/cache_misses.cpp.
#
#   tools/cache_misses.sh sim   simulated by Cachegrind (Linux). Repeatable on any machine.
#   tools/cache_misses.sh hw    the CPU's own counters. Needs a physical Linux machine, or a
#                               Mac with sudo.
#
# `sim` models 48 KB of L1 data cache and 2 MB of L2 with 64-byte lines, like a recent Intel
# server core. It has no prefetcher, so real CPUs will show fewer misses. The misses of the
# replay loop alone (`none`) are subtracted.
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-sim}
burst=1000000

if [[ $mode == hw ]]; then
  cmake -S . -B build >/dev/null
  cmake --build build --target cache_misses >/dev/null
  for depth in 1000 10000 100000; do
    for book in none malloc arena book; do
      printf '%-7s %6d resting: ' "$book" "$depth"
      ./build/cache_misses "$book" "$depth" "$burst"
    done
  done
  exit
fi

# Valgrind does not know the newest instructions, so build for a generic CPU.
cmake -S . -B build-sim -DLOB_NATIVE=OFF >/dev/null
cmake --build build-sim --target cache_misses >/dev/null
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

simulate() {
  valgrind --tool=cachegrind --cache-sim=yes --instr-at-start=no --D1=49152,12,64 \
    --LL=2097152,16,64 --cachegrind-out-file=/dev/null \
    ./build-sim/cache_misses "$1" "$2" "$3" >"$4/$1-$2" 2>&1
}
export -f simulate
for depth in 1000 10000 100000; do
  for book in none malloc arena book; do echo "$book $depth $burst $out"; done
done | xargs -P "$(nproc)" -L1 bash -c 'simulate "$0" "$@"'

misses() {  # file, label, burst -> misses per command
  grep "$2" "$1" | tr -d , | awk -v n="$burst" '{ printf "%f", $4 / n }'
}
printf '%-8s %-8s %8s %8s %10s %10s\n' resting book L1 L2 'L1 change' 'L2 change'
for depth in 1000 10000 100000; do
  l1_loop=$(misses "$out/none-$depth" 'D1  misses')
  l2_loop=$(misses "$out/none-$depth" 'LLd misses')
  l1_base=$(misses "$out/malloc-$depth" 'D1  misses')
  l2_base=$(misses "$out/malloc-$depth" 'LLd misses')
  for book in malloc arena book; do
    awk -v d="$depth" -v b="$book" -v a1="$(misses "$out/$book-$depth" 'D1  misses')" \
      -v a2="$(misses "$out/$book-$depth" 'LLd misses')" -v l1="$l1_loop" -v l2="$l2_loop" \
      -v b1="$l1_base" -v b2="$l2_base" 'BEGIN {
        # A percentage of almost nothing means nothing.
        change2 = (b2 - l2 < 0.1) ? "-" : sprintf("%+.0f%%", 100 * ((a2 - l2) / (b2 - l2) - 1))
        printf "%-8d %-8s %8.2f %8.2f %9.0f%% %10s\n", d, b, a1 - l1, a2 - l2,
               100 * ((a1 - l1) / (b1 - l1) - 1), change2 }'
  done
done
