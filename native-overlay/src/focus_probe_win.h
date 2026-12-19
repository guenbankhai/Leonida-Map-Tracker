#pragma once
#include <fstream>
#include <iomanip>
#include "vicehook_dyn.h"
#include "app_state.h"
#include "blip_pool_win.h"
#include "focus_diff.h"
#include "shared_state.h"

namespace lmap {

namespace focus_probe {

inline PoolRead readHeader(uintptr_t global, BlipPoolHeader& header, ReadableCache& cache) {
    __try {
        return captureBlipPoolHeader(global, &header, cache);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return PoolRead::Fault;
    }
}

template <typename T>
bool readValue(uintptr_t address, T& value, ReadableCache& cache) {
    if (!blipMemoryReadable(address, sizeof(T), cache)) return false;
    __try {
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline bool readSlot(const BlipPoolHeader& pool, uint32_t handle, ReadableCache& flagsCache,
                     ReadableCache& recordsCache, uint8_t* snapshot = nullptr) {
    const uint32_t slot = handle >> 8u;
    if (!handle || slot >= pool.count) return false;
    const uintptr_t flagsAddress = pool.flags + slot * sizeof(uint32_t);
    const uintptr_t record = pool.entries + slot * pool.stride;
    uint32_t flags = 0;
    if (!readValue(flagsAddress, flags, flagsCache) || !blipSlotUsed(flags, pool.mask) ||
        !blipMemoryReadable(record, pool.stride, recordsCache)) return false;
    __try {
        const auto* bytes = reinterpret_cast<const uint8_t*>(record);
        if (snapshot) {
            std::memcpy(snapshot, bytes, pool.stride);
            bytes = snapshot;
        }
        uint32_t actual;
        std::memcpy(&actual, bytes + kBlipHandleOff, sizeof(actual));
        if (actual != handle ||
            !blipSlotAlive(slot, flags, pool.mask, actual, bytes[kBlipRemovedOff], bytes[kBlipPublishedOff])) {
            return false;
        }
        return *reinterpret_cast<const volatile uint32_t*>(flagsAddress) == flags &&
               *reinterpret_cast<const volatile uint32_t*>(record + kBlipHandleOff) == handle;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace focus_probe

class FocusProbe {
public:
    void tick(double now, const OverlayAppState& state, SharedBridge& bridge) {
        if (m_done) return;
        if (m_open) m_openSeconds += now - m_lastTick;
        m_lastTick = now;
        const bool open = state.nativeMap.active;
        if (open != m_open) {
            m_open = open;
            m_previous.clear();
            if (open) ++m_opening;
        }
        if (m_openSeconds >= 60.0) {
            m_out << "# stopped after 60 s of pause-map time\n";
            m_out.close();
            m_done = true;
            return;
        }
        if (!open || m_openSeconds < m_nextSample) return;
        m_nextSample = m_openSeconds + 0.2;
        if (!m_out.is_open()) {
            m_out.open(state.baseDir / "focus_probe.txt", std::ios::trunc);
            if (!m_out) {
                vh::log("Focus probe: could not open focus_probe.txt");
                m_done = true;
                return;
            }
            m_out << "# Leonida pause-map focus probe (build 1.0.2.1), 5 Hz, 60 s cumulative\n"
                     "# S: sample, map opening, open seconds, native cursor pixels and pan target; hover=MapGenie id\n"
                     "# Candidate raw/validated handle/MapGenie id; - means unavailable or no match\n"
                     "# D: sample, byte offset, handle/MapGenie id:old>new; only 1 or 2 changed records\n";
        }
        sample(state, bridge);
        m_out.flush();
        m_done = !m_out;
    }

private:
    void sample(const OverlayAppState& state, SharedBridge& bridge) {
        using namespace focus_probe;
        bridge.takeFocusPinHandles(m_pinsVersion, m_pins);
        const auto base = reinterpret_cast<uintptr_t>(bridge.gameBase);
        const auto* hover = state.data.getMarker(state.hoveredMarker);
        const auto& map = state.nativeMap;
        m_out << "S " << ++m_samples << " open=" << m_opening << " t=" << std::fixed << std::setprecision(2)
              << m_openSeconds << std::setprecision(1) << " cursor=" << map.cursorX << ',' << map.cursorY
              << " target=" << map.targetX << ',' << map.targetY << " hover=";
        if (hover) m_out << hover->id;
        else m_out << '-';

        BlipPoolHeader pool{};
        ReadableCache globals, flags, records;
        const auto result = readHeader(base + kBlipPoolRva, pool, globals);
        if (result != PoolRead::Ok) {
            m_out << " pool=" << blipPoolError(result) << '\n';
            m_previous.clear();
            return;
        }

        m_current.clear();
        m_current.reserve(m_pins.size());
        for (const auto& [id, handle] : m_pins) {
            auto& record = m_current.emplace_back();
            record.handle = handle;
            record.mapGenieId = id;
            if (!readSlot(pool, handle, flags, records, record.bytes.data())) m_current.pop_back();
        }
        std::sort(m_current.begin(), m_current.end(), [](const auto& a, const auto& b) { return a.handle < b.handle; });
        const size_t matched = diffFocusRecords(m_previous, m_current, m_offsets);
        m_out << " pins=" << m_current.size() << '/' << m_pins.size() << " compared=" << matched;

        const auto candidate = [&](const char* name, uintptr_t address) {
            m_out << ' ' << name << '=';
            uint32_t raw = 0;
            if (!readValue(address, raw, globals)) {
                m_out << "-/-/-";
                return;
            }
            m_out << "0x" << std::hex << raw << std::dec << '/';
            if (!readSlot(pool, raw, flags, records)) {
                m_out << "-/-";
                return;
            }
            m_out << "0x" << std::hex << raw << std::dec << '/';
            const auto pin = std::lower_bound(m_current.begin(), m_current.end(), raw,
                                             [](const auto& rec, uint32_t handle) { return rec.handle < handle; });
            if (pin != m_current.end() && pin->handle == raw) m_out << pin->mapGenieId;
            else m_out << '-';
        };

        // Build 1.0.2.1, traced from the cursor result at 0x232302A into 0x23247C0.
        // The latter stores the handle at controller +0x68/+0x7C and publishes these two mirrors.
        uintptr_t mapManager = 0, blipManager = 0;
        readValue(base + 0x74FC260u, mapManager, globals);
        readValue(base + 0x999ABD0u, blipManager, globals);
        candidate("mapMgr+4BC", mapManager + 0x4BCu); // 0x23248FB -> 0x22DDFD0
        candidate("blipMgr+650", blipManager + 0x650u); // 0x23248D6; also written by 0x2324CD2

        // VISE map_ctx_* and the selected-location natives. These are context keys.
        uint32_t count = 0;
        uintptr_t keys = 0;
        const bool countReadable = readValue(base + 0x98F8054u, count, globals);
        readValue(base + 0x98F8058u, keys, globals);
        m_out << " contextDepth=";
        if (countReadable) m_out << count;
        else m_out << '-';
        candidate("contextFirst", count ? keys : 0);
        candidate("inspectedContext", base + 0x98F808Cu);
        uint8_t inspecting = 0;
        m_out << " inspecting=";
        if (readValue(base + 0x98F8089u, inspecting, globals)) m_out << static_cast<unsigned>(inspecting);
        else m_out << '-';
        candidate("contextNew", base + 0x9E2549Cu);
        candidate("contextOld", base + 0x9E254A0u);

        // Drop the diff baseline if the pool was replaced during the sample.
        BlipPoolHeader after{};
        if (readHeader(base + kBlipPoolRva, after, globals) != PoolRead::Ok ||
            pool.entries != after.entries || pool.flags != after.flags || pool.count != after.count ||
            pool.mask != after.mask) {
            m_out << " pool=changed\n";
            m_previous.clear();
            return;
        }
        m_out << '\n';

        for (size_t i = 0; i < m_offsets.size(); ++i) {
            const auto& offset = m_offsets[i];
            if (offset.count == 0 || offset.count > offset.changes.size()) continue;
            m_out << "D " << m_samples << " +0x" << std::hex << i << std::dec;
            for (unsigned j = 0; j < offset.count; ++j) {
                const auto& change = offset.changes[j];
                m_out << " 0x" << std::hex << change.handle << std::dec << '/' << change.mapGenieId
                      << ':' << std::hex << static_cast<unsigned>(change.before) << '>'
                      << static_cast<unsigned>(change.after) << std::dec;
            }
            m_out << '\n';
        }
        m_previous.swap(m_current);
    }

    std::ofstream m_out;
    std::unordered_map<int64_t, uint32_t> m_pins;
    std::vector<FocusRecord> m_previous, m_current;
    std::vector<FocusOffsetDiff> m_offsets;
    uint64_t m_pinsVersion = 0;
    unsigned m_samples = 0, m_opening = 0;
    double m_lastTick = 0.0, m_openSeconds = 0.0, m_nextSample = 0.0;
    bool m_open = false, m_done = false;
};

}  // namespace lmap
