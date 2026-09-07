#include "order_book.hpp"
#include <iostream>
#include <vector>
#include <chrono>
#include <algorithm>
#include <iomanip>
#include <random>

using namespace std::chrono;

struct LatencyResult {
    double mean;
    double p50;
    double p90;
    double p99;
    double p99_9;
    double max;
};

LatencyResult calculate_statistics(std::vector<long long>& latencies) {
    std::sort(latencies.begin(), latencies.end());
    size_t n = latencies.size();
    
    double sum = 0;
    for (auto l : latencies) sum += l;

    return {
        .mean = sum / n,
        .p50 = static_cast<double>(latencies[n * 0.50]),
        .p90 = static_cast<double>(latencies[n * 0.90]),
        .p99 = static_cast<double>(latencies[n * 0.99]),
        .p99_9 = static_cast<double>(latencies[n * 0.999]),
        .max = static_cast<double>(latencies.back())
    };
}

int main() {
    const size_t NUM_ORDERS = 1'000'000;
    OrderBook book(NUM_ORDERS * 2);
    std::vector<OrderCommand> orders;
    orders.reserve(NUM_ORDERS);

    std::mt19937 rng(42); // Deterministic seed for reproducible benchmarks
    std::uniform_int_distribution<Price> price_dist(1000, 1050);
    std::uniform_int_distribution<Quantity> qty_dist(10, 100);
    std::uniform_int_distribution<int> side_dist(0, 1);
    std::uniform_int_distribution<int> cancel_dist(1, 10);

    // Pre-generate order flow to isolate matching engine latency from RNG overhead
    std::cout << "Generating " << NUM_ORDERS << " test orders...\n";
    std::vector<OrderId> active_ids;
    for (size_t i = 1; i <= NUM_ORDERS; ++i) {
        if (!active_ids.empty() && cancel_dist(rng) > 8) { // 20% chance to cancel an existing order
            OrderId cancel_id = active_ids[rng() % active_ids.size()];
            orders.push_back({OrderType::Cancel, cancel_id, 0, 0, Side::Buy});
        } else {
            Side side = (side_dist(rng) == 0) ? Side::Buy : Side::Sell;
            orders.push_back({OrderType::Limit, i, price_dist(rng), qty_dist(rng), side});
            active_ids.push_back(i);
        }
    }

    // Warm-up cache
    for(size_t i = 0; i < 1000; ++i) {
        book.process_order(orders[i]);
    }

    std::vector<long long> latencies;
    latencies.reserve(NUM_ORDERS - 1000);

    std::cout << "Running latency benchmark...\n";
    for (size_t i = 1000; i < NUM_ORDERS; ++i) {
        auto start = high_resolution_clock::now();
        
        book.process_order(orders[i]);
        
        auto end = high_resolution_clock::now();
        latencies.push_back(duration_cast<nanoseconds>(end - start).count());
    }

    LatencyResult stats = calculate_statistics(latencies);

    std::cout << "\n=========================================\n";
    std::cout << "       LOB MATCHING ENGINE LATENCY       \n";
    std::cout << "=========================================\n";
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "Samples:  " << latencies.size() << " orders\n";
    std::cout << "Mean:     " << stats.mean << " ns\n";
    std::cout << "p50:      " << stats.p50 << " ns\n";
    std::cout << "p90:      " << stats.p90 << " ns\n";
    std::cout << "p99:      " << stats.p99 << " ns\n";
    std::cout << "p99.9:    " << stats.p99_9 << " ns\n";
    std::cout << "Max:      " << stats.max << " ns\n";
    std::cout << "=========================================\n";

    return 0;
}