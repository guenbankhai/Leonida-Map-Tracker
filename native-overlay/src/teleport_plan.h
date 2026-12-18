#pragma once
#include <cstdint>

namespace lmap {

class TeleportGate {
public:
    bool accept(uint64_t nowMs) {
        if (m_busy || nowMs < m_readyMs) return false;
        m_busy = true;
        return true;
    }

    void finish(uint64_t nowMs) {
        m_busy = false;
        m_readyMs = nowMs + kCooldownMs;
    }

    static constexpr uint64_t kCooldownMs = 1500;

private:
    uint64_t m_readyMs = 0;
    bool m_busy = false;
};

// Wait for collision to settle, then space out the height probes. A final look at the deadline
// also covers destinations where the game's collision flag never gets set.
class TeleportWait {
public:
    enum class Action { Wait, Probe, FinalProbe };

    static constexpr int kProbeCount = 4;
    static constexpr uint64_t kProbeIntervalMs = 500;
    static constexpr uint64_t kTimeoutMs = 2500;

    void start(uint64_t nowMs) {
        *this = TeleportWait{};
        m_startMs = nowMs;
    }

    Action tick(uint64_t nowMs, bool collisionLoaded) {
        if (nowMs - m_startMs >= kTimeoutMs) return Action::FinalProbe;
        if (++m_ticks < 3 || !collisionLoaded) {
            m_loadedTicks = 0;
            return Action::Wait;
        }
        ++m_loadedTicks;
        if (m_loadedTicks < 2 || nowMs < m_nextProbeMs) return Action::Wait;
        m_nextProbeMs = nowMs + kProbeIntervalMs;
        return ++m_probes == kProbeCount ? Action::FinalProbe : Action::Probe;
    }

    uint64_t elapsedMs(uint64_t nowMs) const { return nowMs - m_startMs; }
    int loadedTicks() const { return m_loadedTicks; }

private:
    uint64_t m_startMs = 0;
    uint64_t m_nextProbeMs = 0;
    int m_ticks = 0;
    int m_loadedTicks = 0;
    int m_probes = 0;
};

// What the game said about the destination
struct TeleportFloor {
    bool hasGround = false;
    float groundZ = 0.0f;
    bool hasWater = false;
    float waterZ = 0.0f;
};

// After a landing on water alone, the ground may still turn up above the player: land that was slow to
// load, as the game also gives a water level under the land.
inline bool teleportSankUnderGround(const TeleportFloor& f, float playerZ) {
    return f.hasGround && f.groundZ < 1200.0f && f.groundZ > playerZ + 1.0f;
}

// Where to put the player: on the ground, or at the surface when the ground is under water. Out at
// sea the game gives no ground at all: the water is enough then, once the ground had its chance
// (waterAlone), as a ground still loading must not be mistaken for the sea. False: nowhere to land.
inline bool teleportArrivalZ(const TeleportFloor& f, bool waterAlone, float& outZ) {
    const bool underWater = f.hasWater && f.waterZ > f.groundZ + 1.0f;
    if (f.hasGround && f.groundZ < 1200.0f && (underWater || f.groundZ > -20.0f)) {
        outZ = underWater ? f.waterZ + 0.5f : f.groundZ + 1.2f;
        return true;
    }
    if (f.hasWater && waterAlone) {
        outZ = f.waterZ + 0.5f;
        return true;
    }
    return false;
}

}  // namespace lmap
