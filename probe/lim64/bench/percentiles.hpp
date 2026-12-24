#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace lob {

inline void print_header() {
    std::printf("%-34s %9s %8s %8s %8s %8s %9s\n", "nanoseconds", "samples", "p50", "p90", "p99",
                "p99.9", "max");
}

inline void print_percentiles(const char* name, std::vector<std::uint32_t> samples) {
    if (samples.empty()) return;
    std::sort(samples.begin(), samples.end());
    const auto at = [&](double q) {
        return samples[static_cast<std::size_t>(q * static_cast<double>(samples.size() - 1))];
    };
    std::printf("%-34s %9zu %8u %8u %8u %8u %9u\n", name, samples.size(), at(0.50), at(0.90),
                at(0.99), at(0.999), samples.back());
}

}  // namespace lob
