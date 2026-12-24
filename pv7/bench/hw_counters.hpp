#pragma once
// Reads the CPU's own cache-miss counters for the calling thread, where that is possible.
//
//   Linux  perf_event_open. Needs a CPU that exposes its counters: a physical machine, or
//          one of the few virtual machines that pass them through.
//   macOS  the private kperf framework, which needs root. Apple does not document it.
//
// If the counters are unavailable it prints why, and never a made-up number.
#include <algorithm>
#include <cstdlib>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#if defined(__linux__)
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#elif defined(__APPLE__)
#include <dlfcn.h>
#endif

namespace lob {

class HwCounters {
public:
    HwCounters() { open(); }

    void start() { before_ = read(); }
    void stop() { after_ = read(); }

    void print(double commands) const {
        if (names_.empty()) return void(std::printf(" hw_counters unavailable: %s", why_.c_str()));
        for (std::size_t i = 0; i < names_.size(); ++i)
            std::printf(" %s %.3f", names_[i].c_str(),
                        static_cast<double>(after_[i] - before_[i]) / commands);
    }

private:
    static constexpr std::size_t kMax = 8;
    using Values = std::array<std::uint64_t, kMax>;

#if defined(__linux__)
    // ARM has standard event numbers for each cache level. Elsewhere, Linux's generic names
    // are the best there is, and "last level" may mean L3.
    void open() {
#if defined(__aarch64__)
        std::uint32_t type = 0;
        for (const char* path : {"/sys/bus/event_source/devices/armv8_pmuv3_0/type",
                                 "/sys/bus/event_source/devices/armv8_pmuv3/type"})
            if (std::FILE* f = std::fopen(path, "r")) {
                if (std::fscanf(f, "%u", &type) != 1) type = 0;
                std::fclose(f);
            }
        if (type == 0) return void(why_ = "no ARM performance unit");
        // EVENTS is name:hexcode,name:hexcode
        std::string e = std::getenv("EVENTS");
        for (std::size_t at = 0; at < e.size();) {
            const std::size_t end = std::min(e.find(',', at), e.size());
            const std::string one = e.substr(at, end - at);
            const std::size_t colon = one.find(':');
            add(one.substr(0, colon).c_str(), type, std::stoul(one.substr(colon + 1), nullptr, 16));
            at = end + 1;
        }
#else
        const auto cache = [](std::uint64_t which) {
            return which | (PERF_COUNT_HW_CACHE_OP_READ << 8) |
                   (std::uint64_t{PERF_COUNT_HW_CACHE_RESULT_MISS} << 16);
        };
        add("L1D_read_misses", PERF_TYPE_HW_CACHE, cache(PERF_COUNT_HW_CACHE_L1D));
        add("last_level_misses", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_MISSES);
        add("instructions", PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS);
#endif
    }
    void add(const char* name, std::uint32_t type, std::uint64_t config) {
        perf_event_attr attr{};
        attr.size = sizeof(attr);
        attr.type = type;
        attr.config = config;
        attr.exclude_kernel = 1;
        attr.exclude_hv = 1;
        attr.pinned = 1;  // no silent sharing of counters
        const auto fd = static_cast<int>(syscall(SYS_perf_event_open, &attr, 0, -1, -1, 0));
        if (fd < 0) {
            why_ = std::strerror(errno);
            return;
        }
        fds_.push_back(fd);
        names_.emplace_back(name);
    }
    Values read() const {
        Values v{};
        for (std::size_t i = 0; i < fds_.size(); ++i)
            if (::read(fds_[i], &v[i], sizeof(v[i])) != sizeof(v[i])) v[i] = 0;
        return v;
    }
    std::vector<int> fds_;

#elif defined(__APPLE__)
    template <typename F>
    static F symbol(void* library, const char* name) {
        return reinterpret_cast<F>(dlsym(library, name));
    }
    void open() {
        void* kperf = dlopen("/System/Library/PrivateFrameworks/kperf.framework/kperf", RTLD_LAZY);
        void* data = dlopen("/System/Library/PrivateFrameworks/kperfdata.framework/kperfdata", RTLD_LAZY);
        if (!kperf || !data) return void(why_ = "kperf framework not found");
        using Int = int (*)(int);
        using U32 = int (*)(std::uint32_t);
        const auto force_all = symbol<Int>(kperf, "kpc_force_all_ctrs_set");
        const auto set_config = symbol<int (*)(std::uint32_t, std::uint64_t*)>(kperf, "kpc_set_config");
        const auto counting = symbol<U32>(kperf, "kpc_set_counting");
        const auto thread_counting = symbol<U32>(kperf, "kpc_set_thread_counting");
        get_ = symbol<Get>(kperf, "kpc_get_thread_counters");
        const auto db_create = symbol<int (*)(const char*, void**)>(data, "kpep_db_create");
        const auto cfg_create = symbol<int (*)(void*, void**)>(data, "kpep_config_create");
        const auto cfg_force = symbol<int (*)(void*)>(data, "kpep_config_force_counters");
        const auto db_event = symbol<int (*)(void*, const char*, void**)>(data, "kpep_db_event");
        const auto cfg_add = symbol<int (*)(void*, void**, std::uint32_t, std::uint32_t*)>(data, "kpep_config_add_event");
        const auto cfg_classes = symbol<int (*)(void*, std::uint32_t*)>(data, "kpep_config_kpc_classes");
        const auto cfg_map = symbol<int (*)(void*, std::size_t*, std::size_t)>(data, "kpep_config_kpc_map");
        const auto cfg_kpc = symbol<int (*)(void*, std::uint64_t*, std::size_t)>(data, "kpep_config_kpc");
        if (!force_all || !set_config || !counting || !thread_counting || !get_ || !db_create ||
            !cfg_create || !cfg_force || !db_event || !cfg_add || !cfg_classes || !cfg_map || !cfg_kpc)
            return void(why_ = "kperf functions not found");

        if (force_all(1) != 0) return void(why_ = "needs root: run with sudo");
        void* db = nullptr;
        void* cfg = nullptr;
        if (db_create(nullptr, &db) != 0 || cfg_create(db, &cfg) != 0 || cfg_force(cfg) != 0)
            return void(why_ = "no counter database for this CPU");

        // Which names exist depends on the chip. Whatever it does not know is left out.
        std::vector<std::string> found;
        for (const char* name : {"L1D_CACHE_MISS_LD_NONSPEC", "L1D_CACHE_MISS_LD", "L1D_CACHE_MISS_ST_NONSPEC",
                                 "L2_CACHE_MISS_LD_NONSPEC", "L2_CACHE_MISS_LD", "INST_ALL"}) {
            void* event = nullptr;
            if (db_event(db, name, &event) == 0 && cfg_add(cfg, &event, 1, nullptr) == 0)
                found.emplace_back(name);
        }
        std::uint32_t classes = 0;
        std::array<std::uint64_t, 64> registers{};
        if (cfg_classes(cfg, &classes) != 0 || cfg_map(cfg, map_.data(), sizeof(map_)) != 0 ||
            cfg_kpc(cfg, registers.data(), sizeof(registers)) != 0 ||
            set_config(classes, registers.data()) != 0 || counting(classes) != 0 ||
            thread_counting(classes) != 0)
            return void(why_ = "could not start the counters");
        names_ = found;
    }
    Values read() const {
        std::array<std::uint64_t, 64> raw{};
        Values v{};
        if (names_.empty() || get_(0, 64, raw.data()) != 0) return v;
        for (std::size_t i = 0; i < names_.size() && i < kMax; ++i) v[i] = raw[map_[i]];
        return v;
    }
    using Get = int (*)(std::uint32_t, std::uint32_t, std::uint64_t*);
    Get get_ = nullptr;
    std::array<std::size_t, 64> map_{};

#else
    void open() { why_ = "unsupported system"; }
    Values read() const { return {}; }
#endif

    std::vector<std::string> names_;
    std::string why_ = "none found";
    Values before_{}, after_{};
};

}  // namespace lob
