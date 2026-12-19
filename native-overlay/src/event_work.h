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
    bool duplicates;
};
constexpr EventWork workFor(GameEvent event, bool services = false, bool mapOpen = false) {
    return {event != GameEvent::PauseKey && (event != GameEvent::Settings || !mapOpen),
            event == GameEvent::Load || event == GameEvent::MapClose,
            event == GameEvent::Load || event == GameEvent::MapClose || event == GameEvent::PauseKey,
            event == GameEvent::Load || event == GameEvent::MapClose,
            event == GameEvent::Load || (event == GameEvent::MapClose && services)};
}

enum class ResyncStatus { Idle, Pending, Running, Done };

class ResyncRequest {
public:
    void request() {
        std::lock_guard lock(m_mutex);
        if (m_status != ResyncStatus::Running) m_status = ResyncStatus::Pending;
    }
    bool start(bool mapOpen) {
        std::lock_guard lock(m_mutex);
        if (mapOpen || m_status != ResyncStatus::Pending) return false;
        m_status = ResyncStatus::Running;
        return true;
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

enum class PinDelta { Keep, Remove, Replace, Restyle };
template<class Pin>
PinDelta pinDelta(const Pin& current, const Pin* wanted) {
    if (!wanted) return PinDelta::Remove;
    if (current.wx != wanted->wx || current.wy != wanted->wy || current.sprite != wanted->sprite ||
        current.label != wanted->label || current.style != wanted->style) return PinDelta::Replace;
    return current.dimmed == wanted->dimmed ? PinDelta::Keep : PinDelta::Restyle;
}

template<class Pin>
struct PinChange {
    uint64_t id;
    std::optional<Pin> target;
};

// Prepare the delta on the overlay thread. Keep the new ordering for additions.
template<class Pin>
std::vector<PinChange<Pin>> diffPinTargets(const std::vector<Pin>& before, const std::vector<Pin>& after) {
    std::unordered_map<uint64_t, const Pin*> previous;
    previous.reserve(before.size());
    for (const auto& pin : before) previous.emplace(pin.id, &pin);
    std::vector<PinChange<Pin>> changes;
    for (const auto& pin : after) {
        const auto current = previous.find(pin.id);
        if (current == previous.end()) {
            changes.push_back({pin.id, pin});
        } else {
            if (pinDelta(*current->second, &pin) != PinDelta::Keep) changes.push_back({pin.id, pin});
            previous.erase(current);
        }
    }
    for (const auto& entry : previous) changes.push_back({entry.first, std::nullopt});
    return changes;
}

struct PinBuildCounts {
    int mode = -1;
    size_t target = 0, dupes = 0, filtered = 0;
};

// Replacement pairs already remove their own handle before creating its replacement.
template<class Step>
bool orderPinSwap(std::vector<Step>& steps, size_t retiring, bool switchingMode,
                  size_t live, size_t newIds, size_t cap) {
    const bool overlap = switchingMode && live <= cap && newIds <= cap - live;
    if (overlap) std::rotate(steps.begin(), steps.begin() + retiring, steps.end());
    return overlap && retiring != 0;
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
