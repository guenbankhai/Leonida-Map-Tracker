#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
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
            event == GameEvent::Load,
            event == GameEvent::Load || event == GameEvent::MapClose || event == GameEvent::PauseKey,
            event == GameEvent::Load || event == GameEvent::MapClose,
            event == GameEvent::MapClose && services};
}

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
