lscpu | grep -E 'Model|L2|L3|Vendor'; uname -r; ls /sys/bus/event_source/devices/; cat /sys/kernel/mm/transparent_hugepage/enabled; getconf PAGESIZE
sudo sysctl -w kernel.perf_event_paranoid=-1
g++ -std=c++20 -O2 -pthread probe/floor2.cpp -o floor2
sudo iptables -S | wc -l; sudo iptables -t nat -S | head; lsmod | grep -c conntrack
fl(){ for i in 1 2; do for a in "r r" "p r" "r p" "p p" "i i" "r r 4000000" "p p 4000000"; do ./floor2 $a | sed "s/^/$1 /"; done; done; }
fl plain
sudo iptables -t raw -A OUTPUT -o lo -j NOTRACK; sudo iptables -t raw -A PREROUTING -i lo -j NOTRACK
fl notrack
sudo iptables -F; sudo iptables -t nat -F; sudo iptables -t raw -F; sudo nft flush ruleset
sudo sysctl -w net.ipv4.tcp_timestamps=0 net.ipv4.tcp_sack=0
fl flushed-nots
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++ >/dev/null && cmake --build build --target cache_misses 2>&1 | tail -1
for ev in 03,17,52,53 16,17,34,2d 2a,2b,36,37 19,13,24,11 10,08,05,25; do for d in 30000 100000 300000; do for b in none book-malloc book-plain-arena book; do echo "E $d $b $(EV=$ev ./build/cache_misses $b $d)"; done; done; done
