cd pv7; lscpu | grep -E 'Model|L2'; uname -r
sudo sysctl -w kernel.perf_event_paranoid=-1
cat > ev.txt <<P
REFILL:17,REFILL_RD:52,REFILL_WR:53,REFILL_HWPRF:81BD
REFILL:17,HWPRF:8155,L2_RD:50,L2_WR:51,LLMISS_RD:37
P
g++ -std=c++20 -O3 -march=native -Iinclude -Ibench bench/cache_misses.cpp src/server.cpp -pthread -o cm || exit 1
for r in 1 2 3; do while read e; do for d in 30000 100000 300000; do for b in none stl-malloc stl-arena book-malloc book-plain-arena book; do echo "Q $d $b $(EVENTS=$e ./cm $b $d)"; done; done; done < ev.txt; done
