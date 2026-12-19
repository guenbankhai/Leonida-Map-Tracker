#pragma once
#include <windows.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "blip_probe.h"
#include "config.h"
#include "event_work.h"
#include "perf_log.h"
#include "game_sync.h"
#include "teleport_plan.h"

namespace lmap {

struct TargetWaypoint {
    double x = 0.0, y = 0.0;
    bool active = false;
    bool operator==(const TargetWaypoint&) const = default;
};

struct TargetMarkerWorld {
    double x = 0.0, y = 0.0;
    std::optional<double> z;
    TargetWaypoint waypoint;
    bool operator==(const TargetMarkerWorld&) const = default;
};

struct TargetMarkerScreen {
    uint64_t revision = 0;
    float x = 0.0f, y = 0.0f;
    float distance = 0.0f;
    bool visible = false;
    bool operator==(const TargetMarkerScreen&) const = default;
};

struct PlayerTelemetry {
    bool valid = false;
    double wx = 0.0;
    double wy = 0.0;
    double wz = 0.0;
    bool screenFadedOut = false;
    TargetWaypoint waypoint;
    TargetMarkerScreen targetMarker;
};

struct TeleportRequest {
    bool pending = false;
    double wx = 0.0;
    double wy = 0.0;
    // Texts of the player's language (UTF-8), chosen by the overlay thread for the script thread
    std::string notReadyText;
    std::string failedText;  // no ground found, the player is back where they were
};

struct SharedBridge {
    struct OverlayWake {
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ~OverlayWake() { if (event) CloseHandle(event); }
        void signal() const { if (event) SetEvent(event); }
    } overlayWake;
    std::atomic<bool> startupReady{false};
    std::atomic<bool> pauseKeyPressed{false};
    std::atomic<bool> popupDistanceNeeded{false};
    std::atomic<bool> targetWorldAvailable{false};
    std::atomic<uint64_t> pinTargetsLoad{0};
    std::atomic<uint64_t> pinTargetsMapClose{0};
    std::atomic<int> pinTargetsCap{-1};
    std::shared_ptr<const GameItemMap> gameItems;
    std::unordered_set<uint32_t> serviceSprites;
    PerfLog perf;
    void* gameBase = nullptr;
    uint32_t gameVersion = 0;

    std::mutex telemetryMtx;
    PlayerTelemetry telemetry;

    std::atomic<bool> targetMarkerEnabled{false};
    std::mutex targetMarkerMtx;
    std::optional<TargetMarkerWorld> targetMarker;
    uint64_t targetMarkerRevision = 0;

    uint64_t setTargetMarker(std::optional<TargetMarkerWorld> marker) {
        std::lock_guard<std::mutex> lock(targetMarkerMtx);
        if (targetMarker != marker) {
            targetMarker = marker;
            targetWorldAvailable.store(marker.has_value(), std::memory_order_relaxed);
            ++targetMarkerRevision;
        }
        return targetMarkerRevision;
    }

    std::optional<TargetMarkerWorld> readTargetMarker(uint64_t& revision) {
        std::lock_guard<std::mutex> lock(targetMarkerMtx);
        revision = targetMarkerRevision;
        return targetMarker;
    }

    std::mutex tpMtx;
    TeleportRequest tpReq;
    std::atomic<bool> teleportPending{false};
    TeleportGate tpGate;  // guarded by tpMtx, including while the script is landing

    ResyncRequest resync;
    std::atomic<bool> menuOpen{false};
    std::atomic<bool> nativeMapOpen{false};
    std::atomic<uint64_t> nativeMapCloses{0};
    std::atomic<bool> bindingKey{false};
    std::array<std::atomic<UINT>, kKeyActions> hotkeys{};

    void publishHotkeys(const Config& cfg) {
        for (int i = 0; i < kKeyActions; ++i) {
            hotkeys[i].store(cfg.key(static_cast<KeyAction>(i)), std::memory_order_relaxed);
        }
    }

    UINT hotkey(KeyAction action) const {
        return hotkeys[static_cast<int>(action)].load(std::memory_order_relaxed);
    }


    std::atomic<bool> toggleMenuRequested{false};
    std::atomic<bool> toggleOverlayRequested{false};
    std::atomic<bool> quickCollectRequested{false};
    std::atomic<UINT> quickTeleportRequested{0};
    std::atomic<int>  syncDelayNudge{0};  // +/- steps from '[' and ']' hotkeys
    std::atomic<bool> shutdownRequested{false};

    // Game progress sync: the script thread queues hashes the game reports as found,
    // the overlay thread turns them into collected markers.
    std::atomic<bool> gameSyncEnabled{true};
    std::mutex foundMtx;
    std::vector<uint32_t> foundHashes;
    std::optional<std::string> syncState;
    std::optional<GameAnswers> loadSnapshot;
    std::optional<std::vector<ProbeBlip>> loadServiceBlips;
    uint64_t finishedLoad = 0;

    // Items matched by position: hash plus where the player stood when the game first reported it.
    struct FoundAt {
        uint32_t hash = 0;
        double wx = 0.0;
        double wy = 0.0;
        // Where the player went in the last minutes (base jumps: reported at the landing), oldest first
        std::vector<std::pair<double, double>> trail;
    };
    std::vector<FoundAt> foundAt;

    // The script thread reads game blips. The overlay matches them against its MapGenie data.
    std::atomic<bool> scanServiceBlips{false};
    std::mutex serviceBlipMtx;
    struct ServiceBlips {
        uint64_t load;
        std::vector<ProbeBlip> blips;
    };
    std::optional<ServiceBlips> serviceBlipScan;

    void pushServiceBlips(uint64_t load, std::vector<ProbeBlip> blips) {
        std::lock_guard<std::mutex> lk(serviceBlipMtx);
        serviceBlipScan = ServiceBlips{load, std::move(blips)};
        overlayWake.signal();
    }
    std::optional<ServiceBlips> takeServiceBlips() {
        std::lock_guard<std::mutex> lk(serviceBlipMtx);
        return std::exchange(serviceBlipScan, std::nullopt);
    }

    struct ResearchBlips {
        int run = 0;
        uint32_t poolCount = 0;
        size_t own = 0;
        uint32_t unreadable = 0;
        PlayerTelemetry player;
        std::string fow;
        std::vector<ProbeBlip> blips;
    };
    std::vector<ResearchBlips> researchBlipScans;

    void pushResearchBlips(ResearchBlips result) {
        std::lock_guard lock(serviceBlipMtx);
        researchBlipScans.push_back(std::move(result));
        overlayWake.signal();
    }

    std::vector<ResearchBlips> takeResearchBlips() {
        std::lock_guard lock(serviceBlipMtx);
        return std::exchange(researchBlipScans, {});
    }

    // The overlay thread publishes the marker targets, the script thread keeps their game blips.
    struct GamePinTarget {
        uint64_t id = 0;
        double wx = 0.0;
        double wy = 0.0;
        uint32_t style = 0;   // style hash, 0: the default style
        uint32_t sprite = 0;  // sprite hash, 0: the style's own icon
        uint32_t label = 0;   // text key of the game's card, 0: none
        int64_t mapGenieId = 0;  // marker represented by a pause-map pin
        bool dimmed = false;  // a collected game pin
        uint32_t dimStyle = 0;  // filled on the script thread after VISE accepts the look
    };
    std::atomic<int> blipCap{2500};  // game pins: most blips at once, lowered when the game refuses one

    // Game pins: the overlay thread cuts the icons of the shown pin mode, the script thread makes them
    // map sprites of the game (VISE) and answers the sprite of each category.
    struct PinIcon {
        int slot = 0;               // sprite name lmt_pin_<slot>, shared by the modes
        std::vector<int> catIds;    // MapGenie categories drawn with it
        int width = 0;
        int height = 0;
        std::vector<uint8_t> rgba;  // straight alpha
    };
    std::mutex pinIconMtx;
    uint64_t pinIconAsked = 0;
    std::atomic<uint64_t> publishedIconRequest{0};
    std::atomic<uint64_t> publishedIconsMade{0};
    std::vector<PinIcon> pinIconsAsked;
    uint64_t pinIconMade = 0;
    std::unordered_map<int, uint32_t> pinIconSprites;  // category id -> sprite hash, of pinIconMade

    uint64_t askPinIcons(std::vector<PinIcon>&& icons) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        pinIconsAsked = std::move(icons);
        publishedIconRequest.store(++pinIconAsked, std::memory_order_release);
        return pinIconAsked;
    }
    // True (and out filled) when new icons were asked since seen
    bool takePinIconsAsked(uint64_t& seen, std::vector<PinIcon>& out) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        if (seen == pinIconAsked) return false;
        seen = pinIconAsked;
        out = std::move(pinIconsAsked);
        return true;
    }
    void setPinIconsMade(uint64_t asked, std::unordered_map<int, uint32_t>&& sprites) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        pinIconMade = asked;
        pinIconSprites = std::move(sprites);
        publishedIconsMade.store(asked, std::memory_order_release);
        overlayWake.signal();
    }
    // The request the sprites answer, 0 before any
    uint64_t pinIconsMade(std::unordered_map<int, uint32_t>& out) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        if (pinIconMade != 0) out = pinIconSprites;
        return pinIconMade;
    }
    using TargetChange = PinChange<GamePinTarget>;
    std::mutex gamePinsMtx;
    std::vector<GamePinTarget> gamePinTargets;
    std::vector<TargetChange> gamePinChanges;
    uint64_t gamePinsVersion = 0;
    bool gamePinsDimCollected = false;
    bool gamePinsIncremental = false;
    std::atomic<uint64_t> publishedPinVersion{0};

    // Only the overlay publishes. It compares against its own last desired state, while the
    // script is free to consume the latest snapshot even if it missed an intermediate version.
    std::vector<GamePinTarget> previousPinTargets;
    int previousPinCap = -1;
    bool previousDimCollected = false;

    void setGamePinTargets(std::vector<GamePinTarget>&& targets, bool dimCollected = false, bool force = false) {
        const int cap = std::max(0, blipCap.load(std::memory_order_relaxed));
        const bool incremental = cap == previousPinCap && targets.size() <= static_cast<size_t>(cap) &&
                                 previousPinTargets.size() <= static_cast<size_t>(cap);
        auto changes = diffPinTargets(previousPinTargets, targets);
        const bool orderChanged = !incremental && !std::equal(previousPinTargets.begin(), previousPinTargets.end(),
            targets.begin(), targets.end(), [](const auto& left, const auto& right) { return left.id == right.id; });
        if (!force && changes.empty() && !orderChanged && previousDimCollected == dimCollected && previousPinCap == cap) return;

        previousPinTargets = targets;
        previousPinCap = cap;
        previousDimCollected = dimCollected;
        std::lock_guard lock(gamePinsMtx);
        gamePinTargets = std::move(targets);
        gamePinChanges = std::move(changes);
        gamePinsDimCollected = dimCollected;
        gamePinsIncremental = incremental;
        publishedPinVersion.store(++gamePinsVersion, std::memory_order_release);
    }

    // A delta is valid when the script has seen the immediately preceding version.
    bool takeGamePinTargets(uint64_t& seen, std::vector<GamePinTarget>& out, bool* dimCollected = nullptr,
                            std::vector<TargetChange>* changes = nullptr, bool* incremental = nullptr) {
        std::lock_guard lock(gamePinsMtx);
        if (seen == gamePinsVersion) return false;
        if (incremental) *incremental = gamePinsIncremental && seen + 1 == gamePinsVersion;
        seen = gamePinsVersion;
        out = std::move(gamePinTargets);
        if (dimCollected) *dimCollected = gamePinsDimCollected;
        if (changes) *changes = std::move(gamePinChanges);
        return true;
    }

    // Acknowledged pause-map pins, including those still on the open map after a filter change.
    std::unordered_map<int64_t, uint32_t> livePinHandles;
    uint64_t livePinVersion = 0;

    void changeLivePins(const std::vector<std::pair<int64_t, uint32_t>>& added,
                        const std::vector<int64_t>& removed) {
        std::lock_guard lock(gamePinsMtx);
        for (const auto id : removed) livePinHandles.erase(id);
        for (const auto& [id, handle] : added) livePinHandles[id] = handle;
        ++livePinVersion;
    }

    bool takeLivePinHandles(uint64_t& seen, std::unordered_map<int64_t, uint32_t>& out) {
        std::lock_guard lock(gamePinsMtx);
        if (seen == livePinVersion) return false;
        out = livePinHandles;
        seen = livePinVersion;
        return true;
    }

    void setSyncState(std::string text) {
        std::lock_guard lock(foundMtx);
        syncState = std::move(text);
        overlayWake.signal();
    }

    std::optional<std::string> takeSyncState() {
        std::lock_guard lock(foundMtx);
        return std::exchange(syncState, std::nullopt);
    }

    void pushFoundAt(uint32_t hash, double wx, double wy, std::vector<std::pair<double, double>> trail = {}) {
        std::lock_guard<std::mutex> lk(foundMtx);
        const bool notify = foundAt.empty() && foundHashes.empty();
        foundAt.push_back({hash, wx, wy, std::move(trail)});
        if (notify) overlayWake.signal();
    }

    void pushFound(uint32_t hash) {
        std::lock_guard<std::mutex> lk(foundMtx);
        const bool notify = foundAt.empty() && foundHashes.empty();
        foundHashes.push_back(hash);
        if (notify) overlayWake.signal();
    }

    void discardSyncUpdates() {
        std::lock_guard lock(foundMtx);
        foundHashes.clear();
        foundAt.clear();
        loadSnapshot.reset();
        loadServiceBlips.reset();
    }

    void finishLoad(uint64_t load, std::optional<GameAnswers> snapshot, std::vector<ProbeBlip> serviceBlips = {}) {
        std::lock_guard lock(foundMtx);
        finishedLoad = load;
        loadSnapshot = std::move(snapshot);
        loadServiceBlips = std::move(serviceBlips);
        overlayWake.signal();
    }

    uint64_t takeSyncUpdates(std::vector<uint32_t>& hashes, std::vector<FoundAt>& positions,
                             std::optional<GameAnswers>& snapshot, std::optional<std::vector<ProbeBlip>>& serviceBlips) {
        std::lock_guard lock(foundMtx);
        hashes.swap(foundHashes);
        positions.swap(foundAt);
        snapshot = std::exchange(loadSnapshot, std::nullopt);
        serviceBlips = std::exchange(loadServiceBlips, std::nullopt);
        return finishedLoad;
    }

    void updateTelemetry(const PlayerTelemetry& t) {
        std::lock_guard<std::mutex> lk(telemetryMtx);
        telemetry = t;
    }

    void clearTargetTelemetry() {
        std::lock_guard<std::mutex> lock(telemetryMtx);
        telemetry.targetMarker = {};
    }

    PlayerTelemetry readTelemetry() {
        std::lock_guard<std::mutex> lk(telemetryMtx);
        return telemetry;
    }

    bool requestTeleport(double wx, double wy, const std::string& notReadyText, const std::string& failedText) {
        std::lock_guard<std::mutex> lk(tpMtx);
        if (!tpGate.accept(GetTickCount64())) return false;
        tpReq.pending = true;
        tpReq.wx = wx;
        tpReq.wy = wy;
        tpReq.notReadyText = notReadyText;
        tpReq.failedText = failedText;
        teleportPending.store(true, std::memory_order_release);
        return true;
    }

    void finishTeleport() {
        std::lock_guard<std::mutex> lk(tpMtx);
        tpGate.finish(GetTickCount64());
    }

    bool takeTeleport(TeleportRequest& out) {
        if (!teleportPending.load(std::memory_order_acquire)) return false;
        std::lock_guard<std::mutex> lk(tpMtx);
        if (!tpReq.pending) return false;
        out = std::move(tpReq);
        tpReq.pending = false;
        teleportPending.store(false, std::memory_order_release);
        return true;
    }
};

}  // namespace lmap
