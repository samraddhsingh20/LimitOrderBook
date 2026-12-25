cd pv9; lscpu | grep -E 'Model|L2'; uname -r
for v in a b; do (cd $v; g++ -std=c++20 -O3 -march=native -DNDEBUG -Iinclude -Ibench -pthread bench/gateway_latency.cpp src/server.cpp -o ../g$v) & done; wait
for i in 1 2 3 4 5; do for v in a b; do ./g$v | grep -v nanosec | sed "s/^/Q $v /"; done; done
