lscpu | grep -E 'Model|L2'; uname -r; sudo sysctl -w kernel.perf_event_paranoid=-1
B="g++ -std=c++20 -O3 -DNDEBUG -march=native"
for v in old new; do for b in cache_misses engine_latency; do $B -Ipv5/$v/include -Ipv5/$v/bench pv5/$v/bench/$b.cpp -pthread -o $b-$v; done; done
for i in 1 2 3; do for d in 1000 10000 100000; do for v in old new; do for b in book-malloc book-plain-arena book; do echo "T $d $v-$b $(./cache_misses-$v $b $d)"; done; done; done; for v in old new; do echo "$v $(./engine_latency-$v | grep throughput)"; done; done
