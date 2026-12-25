cd "$(dirname "$0")"
lscpu | grep -E 'L2|Model name'; uname -r
g++ -std=c++20 -O3 -march=native -DNDEBUG -Iinclude -Ibench bench/gateway_latency.cpp src/server.cpp -o gw -lpthread || exit 1
q() { n=$1; shift; env "$@" ./gw "10 clients" | sed "s/^/A $n /"; }
for i in $(seq ${RUNS:-9}); do
  q base X=1; q L0 LIM=0; q L0idle LIM=0 IDLE=1; for k in 4 8 16 24 32 40; do q C$k CMDS=$k LIM=1; done
done
