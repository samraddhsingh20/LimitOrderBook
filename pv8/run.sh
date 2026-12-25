cd pv8; lscpu | grep -E 'Model|L2'; uname -r; sudo sysctl -w kernel.perf_event_paranoid=-1
F="-std=c++20 -O3 -march=native -DNDEBUG -Iinclude -Ibench -pthread"
for v in 0 1 2 3; do g++ $F -DVARIANT=$v bench/gateway_latency.cpp src/server.cpp -o g$v & done; g++ $F bench/cache_misses.cpp -o cm & wait
for i in 1 2 3; do for l in "TCP one" "TCP steady 100" "TCP 500 in" "10 clients"; do for v in 0 1 2 3; do ./g$v "$l" | grep -v nanosec | sed "s/^/Q v$v /"; done; done; done
for i in 1 2 3; do for c in 140 200 400; do for d in 100000 300000; do for b in none stl-malloc book-malloc book-plain-arena book; do echo "C $c $d $b $(CAPX=$c ./cm $b $d)"; done; done; done; done
