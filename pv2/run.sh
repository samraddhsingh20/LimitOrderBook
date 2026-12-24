lscpu | grep -E 'Model|L2'; uname -r
sudo sysctl -w kernel.perf_event_paranoid=-1 kernel.kptr_restrict=0
B="g++ -std=c++20 -O3 -DNDEBUG -march=native"
V="main stage st8 st32 lim100"
for v in $V; do $B -Ipv2/$v/include -Ipv2/$v/bench pv2/$v/src/server.cpp pv2/$v/bench/gateway_latency.cpp -pthread -o gw-$v & done; wait
q(){ for i in 1 2 3; do for v in $V; do for l in "50 in one" "500 in" "TCP one"; do ./gw-$v "$l" | grep -v nanosec | sed "s/^/Q $1$v /"; done; done; done; }
q ""
sudo iptables -t raw -A OUTPUT -o lo -j NOTRACK; sudo iptables -t raw -A PREROUTING -i lo -j NOTRACK; sudo sysctl -w net.ipv4.tcp_timestamps=0
V="stage"; q "tuned-"
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++ >/dev/null && cmake --build build --target cache_misses 2>&1 | tail -1
if lscpu | grep -q '12 MiB'; then
for ev in 03,17,52,53 16,17,34,2d 2a,2b,36,37 10,08,11,24; do for d in 10000 30000 100000 300000; do for b in none book-malloc book-plain-arena book; do echo "E $d $b $(EV=$ev ./build/cache_misses $b $d)"; done; done; done; fi
sudo apt-get install -y linux-tools-$(uname -r) >/dev/null 2>&1; P=$(ls /usr/lib/linux-tools/*/perf | tail -1); echo perf $P
$B -g -Ipv2/stage/include -Ipv2/stage/bench pv2/stage/src/server.cpp pv2/stage/bench/gateway_latency.cpp -pthread -o gwp
$P record -q -e cycles:u -o p.data ./gwp "500 in" >/dev/null 2>&1; $P report -i p.data --stdio --no-children --sort symbol 2>/dev/null | grep -v '^#' | grep -v '^$' | head -25
