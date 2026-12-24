cd pv7; lscpu | grep -E 'Model|L2'; uname -r
sudo sysctl -w kernel.perf_event_paranoid=-1
cat > ev.py <<'P'
import json,urllib.request,sys
u='https://raw.githubusercontent.com/torvalds/linux/master/tools/perf/pmu-events/arch/arm64/common-and-microarch.json'
d={e.get('EventName'):e for e in json.load(urllib.request.urlopen(u))}
for g in (['L2D_CACHE_REFILL','L2D_CACHE_REFILL_RD','L2D_CACHE_REFILL_WR','L2D_CACHE_REFILL_L1HWPRF','L2D_CACHE_REFILL_HWPRF'],
          ['L2D_CACHE_REFILL','L2D_CACHE_HWPRF','L2D_CACHE_L1HWPRF','L2D_CACHE_RD','L2D_CACHE_WR'],
          ['L1D_CACHE_REFILL','L1D_CACHE_REFILL_RD','L1D_CACHE_REFILL_WR','LL_CACHE_MISS_RD','STALL_BACKEND_MEM']):
    print(','.join(n+':'+d[n]['EventCode'][2:] for n in g if n in d))
P
python3 ev.py | tee ev.txt
g++ -std=c++20 -O3 -march=native -Iinclude -Ibench bench/cache_misses.cpp src/*.cpp -pthread -o cm || exit 1
for r in 1 2 3; do while read e; do for d in 30000 100000 300000; do for b in none stl-malloc stl-arena book-malloc book-plain-arena book; do echo "Q $d $b $(EVENTS=$e ./cm $b $d)"; done; done; done < ev.txt; done
