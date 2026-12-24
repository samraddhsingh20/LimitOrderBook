lscpu | grep -E 'Model|L2'; uname -r
sudo sysctl -w kernel.perf_event_paranoid=-1 kernel.kptr_restrict=0
B="g++ -std=c++20 -O3 -DNDEBUG -march=native"
V="old L64 L96 L128 L170"
for v in $V; do $B -Ipv4/$v/include -Ipv4/$v/bench pv4/$v/src/server.cpp pv4/$v/bench/gateway_latency.cpp -pthread -o gw-$v & done; wait
q(){ for i in 1 2 3; do for v in $V; do for l in "50 in one" "500 in" "10 clients"; do ./gw-$v "$l" | grep -v nanosec | sed "s/^/Q $1$v /"; done; done; done; }
q ""
zgrep CONFIG_HZ= /boot/config-$(uname -r)
