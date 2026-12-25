cd "$(dirname "$0")"
lscpu | grep -E 'L2|Model name'; uname -r
for v in base two; do
  sed -i 's/#include <cstdio>/#include <cstdio>\n#include <cstdlib>/' $v/bench/gateway_latency.cpp
  g++ -std=c++20 -O3 -march=native -DNDEBUG -I$v/include -I$v/bench $v/bench/gateway_latency.cpp $v/src/server.cpp -o gw-$v -lpthread || exit 1
done
for i in $(seq ${RUNS:-5}); do
  ./gw-base | sed 's/^/A base /'
  ./gw-two | sed 's/^/A one /'
  TWO=1 ./gw-two | sed 's/^/A two /'
done
