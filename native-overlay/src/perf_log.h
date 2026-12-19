#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include "vicehook_dyn.h"

namespace lmap {

inline int64_t qpcNow() {
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    return tick.QuadPart;
}
inline int64_t qpcFrequency() {
    static const int64_t frequency = [] {
        LARGE_INTEGER result;
        QueryPerformanceFrequency(&result);
        return result.QuadPart;
    }();
    return frequency;
}
class TickBudget {
public:
    using Counter = int64_t (*)();

    explicit TickBudget(Counter counter = qpcNow, int64_t duration = qpcFrequency() / 2000)
        : m_counter(counter), m_duration(duration) {}

    bool available() const {
        const auto now = m_counter();
        if (m_end == 0) m_end = now + m_duration;
        return now < m_end;
    }
private:
    Counter m_counter;
    int64_t m_duration;
    mutable int64_t m_end = 0;
};

struct ScanPassTiming {
    uint64_t totalUs = 0;
    uint64_t maxUs = 0;
    unsigned ticks = 0;

    void add(uint64_t us) {
        totalUs += us;
        maxUs = std::max(maxUs, us);
        ++ticks;
    }

    void report(const char* result, uint32_t slots) const {
        if (ticks) vh::log("Perf stock scan %s slots=%u total_ms=%.3f ticks=%u max_tick_ms=%.3f",
                           result, slots, totalUs / 1000.0, ticks, maxUs / 1000.0);
    }
};

class PerfLog {
public:
    enum Phase { Queue, Scan, LoadSync, CloseSync, KeySync, Draw, Present, Natives, PhaseCount };
    bool enabled = false;  // set before the script starts sampling

    void record(Phase phase, uint64_t value) {
        std::lock_guard lock(m_mutex);
        auto& series = m_series[phase];
        ++series.count;
        series.total += value;
        series.peak = std::max(series.peak, value);
        const uint64_t bucket = value < 100 ? value : 100 + (value - 100) / 50;
        ++series.buckets[std::min<uint64_t>(bucket, series.buckets.size() - 1)];
    }
    void elapsed(Phase phase, int64_t start) {
        record(phase, static_cast<uint64_t>((qpcNow() - start) * 1000000 / qpcFrequency()));
    }
    void report() {
        constexpr const char* names[] = {"queue_us", "scan_us", "load_sync_us", "close_sync_us",
                                        "key_sync_us", "draw_us", "present_us", "natives_per_tick"};
        for (int i = 0; i < PhaseCount; ++i) {
            Series series;
            {
                std::lock_guard lock(m_mutex);
                std::swap(series, m_series[i]);
            }
            if (!series.count) continue;
            const auto percentile = [&](uint64_t pct) {
                const auto rank = (series.count * pct + 99) / 100;
                uint64_t seen = 0;
                for (size_t bucket = 0; bucket < series.buckets.size(); ++bucket) {
                    seen += series.buckets[bucket];
                    if (seen >= rank) {
                        if (bucket + 1 == series.buckets.size()) return series.peak;
                        return std::min<uint64_t>(series.peak, bucket < 100 ? bucket : 149 + (bucket - 100) * 50);
                    }
                }
                return series.peak;
            };
            vh::log("Perf %s count=%llu p50=%llu p95=%llu max=%llu total=%llu", names[i],
                    series.count, percentile(50), percentile(95), series.peak, series.total);
        }
    }
private:
    struct Series {
        std::array<uint64_t, 256> buckets{};
        uint64_t count = 0;
        uint64_t total = 0;
        uint64_t peak = 0;
    };
    std::mutex m_mutex;
    std::array<Series, PhaseCount> m_series{};
};

}  // namespace lmap
