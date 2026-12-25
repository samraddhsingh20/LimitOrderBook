cd "$(dirname "$0")"
lscpu | grep -E 'L2|Model name'; uname -r
g++ -std=c++20 -O3 -march=native -DNDEBUG -Iinclude -Ibench bench/gateway_latency.cpp src/server.cpp -o gw -lpthread || exit 1
q() { n=$1; shift; env "$@" ./gw "10 clients" | sed "s/^/A $n /"; }
for i in $(seq ${RUNS:-7}); do
  q base X=1; q L0 LIM=0; q L1 LIM=1; q L2 LIM=2; q L3 LIM=3; q idle IDLE=1; q L1idle LIM=1 IDLE=1; q L2idle LIM=2 IDLE=1
done
