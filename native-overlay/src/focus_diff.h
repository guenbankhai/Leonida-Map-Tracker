#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>
#include "blip_probe.h"

namespace lmap {

struct FocusRecord {
    uint32_t handle;
    int64_t mapGenieId;
    std::array<uint8_t, kBlipStride> bytes;
};

struct FocusByteChange {
    uint32_t handle;
    int64_t mapGenieId;
    uint8_t before;
    uint8_t after;
};

struct FocusOffsetDiff {
    unsigned count = 0;
    std::array<FocusByteChange, 2> changes{};
};

// Both snapshots are sorted by handle. Compare only records with the same handle and MapGenie id.
inline size_t diffFocusRecords(std::span<const FocusRecord> previous, std::span<const FocusRecord> current,
                               std::vector<FocusOffsetDiff>& offsets) {
    offsets.assign(kBlipStride, {});
    size_t matched = 0;
    size_t old = 0;
    for (const auto& record : current) {
        while (old < previous.size() && previous[old].handle < record.handle) ++old;
        if (old == previous.size()) break;
        const auto& prior = previous[old];
        if (prior.handle != record.handle || prior.mapGenieId != record.mapGenieId) continue;
        ++matched;
        if (std::memcmp(prior.bytes.data(), record.bytes.data(), kBlipStride) == 0) continue;
        for (size_t i = 0; i < kBlipStride; ++i) {
            if (prior.bytes[i] == record.bytes[i]) continue;
            auto& diff = offsets[i];
            if (diff.count < diff.changes.size()) {
                diff.changes[diff.count] = {record.handle, record.mapGenieId, prior.bytes[i], record.bytes[i]};
            }
            ++diff.count;
        }
    }
    return matched;
}

}  // namespace lmap
