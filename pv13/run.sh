cd "$(dirname "$0")"
g++ -std=c++20 -O3 -march=native -DNDEBUG -Iinclude -Ibench bench/gateway_latency.cpp src/server.cpp -o new -lpthread || exit 1
g++ -std=c++20 -O3 -march=native -DNDEBUG -Iold/include -Iold/bench old/bench/gateway_latency.cpp old/src/server.cpp -o prev -lpthread || exit 1
echo "RAW date      $(date -u +%Y-%m-%dT%H:%MZ)"
echo "RAW commit    3a7634db7992339ac3bd0626f55ca6c10288bb7b"
echo "RAW system    $(uname -srm)"
echo "RAW cpu       $(lscpu | sed -n 's/^Model name: *//p'), $(nproc) cpus"
lscpu | sed -n 's/^\(L[123][^:]*\): */RAW caches    \1 /p'
echo "RAW compiler  $(g++ --version | head -1), -O3 -march=native"
for i in 1 2 3 4 5; do echo "RAW"; echo "RAW === run $i: gateway_latency \"10 clients\""; ./new "10 clients" | sed 's/^/RAW /'; done
[ $1 -le 4 ] && for i in 1 2 3 4 5; do ./prev | sed 's/^/A prev /'; ./new | sed 's/^/A new /'; done; true
