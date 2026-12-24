lscpu | grep -E 'Model|L2'; uname -r
sudo sysctl -w kernel.perf_event_paranoid=-1 kernel.kptr_restrict=0
B="g++ -std=c++20 -O3 -DNDEBUG -march=native"
V="stage A B C D"
for v in $V; do $B -Ipv3/$v/include -Ipv3/$v/bench pv3/$v/src/server.cpp pv3/$v/bench/gateway_latency.cpp -pthread -o gw-$v & done; wait
q(){ for i in 1 2 3; do for v in $V; do for l in "50 in one" "500 in" "TCP one"; do ./gw-$v "$l" | grep -v nanosec | sed "s/^/Q $1$v /"; done; done; done; }
q ""
