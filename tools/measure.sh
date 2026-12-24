#!/usr/bin/env bash
# Runs every measurement quoted in the README and saves the raw output.
#
#   tools/measure.sh results/NAME.txt [runs]
#   tools/summarise.py results/NAME.txt
#
# Close other programs first. Takes about a minute per run, plus a minute for the cache
# simulation, which is left out where Valgrind is not installed.
set -euo pipefail
cd "$(dirname "$0")/.."
file=${1:?usage: tools/measure.sh results/NAME.txt [runs]}
runs=${2:-5}

cmake -S . -B build >/dev/null
cmake --build build -j4 >/dev/null
mkdir -p "$(dirname "$file")"
{
  echo "date      $(date -u +%Y-%m-%dT%H:%MZ)"
  echo "commit    $(git rev-parse HEAD)$(git diff --quiet HEAD -- include src bench CMakeLists.txt || echo ' + local changes')"
  echo "system    $(uname -srm)"
  if [[ $(uname) == Darwin ]]; then
    echo "cpu       $(sysctl -n machdep.cpu.brand_string), $(sysctl -n hw.ncpu) cores"
  else
    echo "cpu       $(lscpu | sed -n 's/^Model name: *//p'), $(nproc) cpus, hypervisor: $(lscpu | sed -n 's/^Hypervisor vendor: *//p')"
  fi
  # L2 decides what fits, and differs between machines sold under one name.
  [[ $(uname) == Linux ]] && lscpu | sed -n 's/^\(L[123][^:]*\): */caches    \1 /p'
  compiler=$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' build/CMakeCache.txt)
  echo "compiler  $("$compiler" --version | head -1), -O3 -march=native"
  for run in $(seq "$runs"); do
    echo; echo "=== run $run: engine_latency"
    ./build/engine_latency
    echo; echo "=== run $run: gateway_latency"
    ./build/gateway_latency
    echo; echo "=== run $run: ring_vs_mutex"
    ./build/ring_vs_mutex
    echo; echo "=== run $run: cache_misses, time and hardware counters"
    tools/cache_misses.sh hw
  done
  if command -v valgrind >/dev/null; then
    echo; echo "=== cache misses per command, SIMULATED by $(valgrind --version) Cachegrind"
    tools/cache_misses.sh sim
  fi
} | tee "$file"
