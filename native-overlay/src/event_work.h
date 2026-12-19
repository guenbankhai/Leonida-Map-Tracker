#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace lmap {

enum class GameEvent { Load, MapClose, PauseKey, Settings, Duplicates, Collected };
struct EventWork {
    bool pins;
    bool validate;
    bool sync;
    bool waypoint;
};
constexpr EventWork workFor(GameEvent event, bool mapOpen = false) {
    return {event != GameEvent::PauseKey && (event != GameEvent::Settings || !mapOpen),
            event == GameEvent::Load || event == GameEvent::MapClose,
            event == GameEvent::Load || event == GameEvent::MapClose || event == GameEvent::PauseKey,
            event == GameEvent::Load || event == GameEvent::MapClose};
}

enum class ResyncStatus { Idle, Pending, Running, Done };
enum class ResyncKind { None, Manual, ProgressReset };

class ResyncRequest {
public:
    void request() {
        std::lock_guard lock(m_mutex);
        if (m_status != ResyncStatus::Running) m_status = ResyncStatus::Pending;
    }
    void requestReset() {
        std::lock_guard lock(m_mutex);
        m_resetPending = true;
        m_status = ResyncStatus::Pending;
    }
    bool resetPending() {
        std::lock_guard lock(m_mutex);
        return m_resetPending;
    }
    ResyncKind start(bool mapOpen) {
        std::lock_guard lock(m_mutex);
        if (mapOpen || m_status != ResyncStatus::Pending) return ResyncKind::None;
        m_status = ResyncStatus::Running;
        return std::exchange(m_resetPending, false) ? ResyncKind::ProgressReset : ResyncKind::Manual;
    }
    void finish(uint64_t nowMs) {
        std::lock_guard lock(m_mutex);
        if (m_status != ResyncStatus::Running) return;
        m_doneUntil = nowMs + 4000;
        m_status = ResyncStatus::Done;
    }
    ResyncStatus status(uint64_t nowMs) {
        std::lock_guard lock(m_mutex);
        return m_status == ResyncStatus::Done && nowMs >= m_doneUntil ? ResyncStatus::Idle : m_status;
    }
private:
    std::mutex m_mutex;
    ResyncStatus m_status = ResyncStatus::Idle;
    uint64_t m_doneUntil = 0;
    bool m_resetPending = false;
};

template<class Blip, class Match>
bool replaceGameDupes(std::unordered_set<int64_t>& dupes, const std::vector<Blip>& scan, Match match) {
    std::unordered_set<int64_t> live;
    for (const auto& blip : scan) {
        if (const auto id = match(blip)) live.insert(*id);
    }
    if (dupes == live) return false;
    dupes = std::move(live);
    return true;
}

class MissingPinHandles {
public:
    bool check(uint64_t id, bool exists) {
        ++m_checked;
        if (!exists) m_missing.insert(id);
        return !exists;
    }
    void created(uint64_t id) {
        m_rebuilt += m_missing.erase(id);
    }
    size_t checked() const { return m_checked; }
    size_t rebuilt() const { return m_rebuilt; }
private:
    std::unordered_set<uint64_t> m_missing;
    size_t m_checked = 0;
    size_t m_rebuilt = 0;
};

enum class PinDelta { Keep, Replace, Restyle };
template<class Pin>
PinDelta pinDelta(const Pin& current, const Pin& wanted) {
    if (current.wx != wanted.wx || current.wy != wanted.wy || current.sprite != wanted.sprite ||
        current.label != wanted.label || current.style != wanted.style) return PinDelta::Replace;
    return current.dimmed == wanted.dimmed ? PinDelta::Keep : PinDelta::Restyle;
}

struct PinBuildCounts {
    int mode = -1;
    size_t target = 0, dupes = 0, filtered = 0;
};

struct PinStatus {
    int mode = -1;
    size_t live = 0, target = 0;
    bool limited = false;
    bool operator==(const PinStatus&) const = default;
};

// Leave room for blips the game may publish after the map closes.
constexpr size_t kBlipSafetyMargin = 128;
constexpr size_t allowedPins(size_t capacity, size_t nonMod) {
    return capacity > nonMod && capacity - nonMod > kBlipSafetyMargin
        ? capacity - nonMod - kBlipSafetyMargin : 0;
}

// Targets arrive in distance order from nearestUncollected. Skip pins whose
// collected style is unavailable so they do not take space from drawable pins.
template<class Pin, class Budget, class Prepare>
void selectNearestPins(const std::vector<Pin>& targets, size_t cap, size_t& cursor,
                       std::vector<Pin>& selected, const Budget& budget, Prepare prepare) {
    while (cursor < targets.size() && selected.size() < cap && budget.available()) {
        auto target = targets[cursor++];
        if (prepare(target)) selected.push_back(std::move(target));
    }
}

template<class Pins, class Budget, class Remove>
bool retirePinSet(Pins& pins, const Budget& budget, Remove remove) {
    while (!pins.empty() && budget.available()) {
        if (!remove(pins.begin())) return false;
    }
    return pins.empty();
}

// A step may finish one indivisible operation after the deadline. A replacement
// discards pending steps, retaining only mutations already applied to live state.
template<class Step>
class LatestWork {
public:
    void replace(std::vector<Step> steps) {
        m_steps = std::move(steps);
        m_next = 0;
    }
    bool pending() const { return m_next < m_steps.size(); }
    template<class Budget, class Apply>
    void run(Budget& budget, Apply apply) {
        while (pending() && budget.available()) {
            if (!apply(m_steps[m_next++])) {
                m_next = m_steps.size();
                break;
            }
        }
    }
private:
    std::vector<Step> m_steps;
    size_t m_next = 0;
};

}  // namespace lmap
