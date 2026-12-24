cd pv6; lscpu | grep -E 'Model|L2'; uname -r
cmake -S . -B build -DCMAKE_CXX_COMPILER=g++ >/dev/null; cmake --build build -j4 2>&1 | tail -1
ticks(){ awk '/arch_timer/{print "ticks",$3,$4,$5}' /proc/interrupts; }
m(){ for i in 1 2 3; do for l in "TCP one" "TCP steady" "one send" "10 clients"; do $2 ./build/gateway_latency "$l" | grep -v nanosec | sed "s/^/Q $1 /"; done; $2 ./build/loopback_echo | grep -v nanosec | sed "s/^/Q $1 /"; done; }
ticks; m stock ""; ticks
tools/tune_loopback.sh; m tuned ""
sudo sysctl -w kernel.sched_rt_runtime_us=950000 >/dev/null
sudo systemctl stop docker snapd unattended-upgrades cron 2>/dev/null
m tuned-nodaemons ""
timeout 100 bash -c "$(declare -f m); m tuned-fifo 'sudo chrt -f 10'"
