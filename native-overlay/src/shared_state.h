#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "blip_probe.h"
#include "game_progress.h"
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
    float pedHeadingRad = 0.0f;
    float camHeadingRad = 0.0f;
    float speedMs = 0.0f;
    bool inVehicle = false;
    bool screenFadedOut = false;
    uint64_t tickCount = 0;
    TargetWaypoint waypoint;
    TargetMarkerScreen targetMarker;
};

struct TeleportRequest {
    bool pending = false;
    double wx = 0.0;
    double wy = 0.0;
    std::string label;
    // Texts of the player's language (UTF-8), chosen by the overlay thread for the script thread
    std::string notReadyText;
    std::string failedText;  // no ground found, the player is back where they were
    std::string doneFormat;  // "%s (%.0f, %.0f, Z=%.1f)" conversions, as the English one
};

struct SharedBridge {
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
    TeleportGate tpGate;  // guarded by tpMtx, including while the script is landing

    std::atomic<bool> menuOpen{false};
    std::atomic<bool> nativeMapOpen{false};
    std::atomic<uint64_t> nativeMapCloses{0};
    std::atomic<bool> typingText{false};  // a text field of the menu has the keyboard: no hotkeys
    std::atomic<bool> toggleMenuRequested{false};
    std::atomic<bool> toggleOverlayRequested{false};
    std::atomic<bool> quickCollectRequested{false};
    std::atomic<UINT> quickTeleportRequested{0};
    std::atomic<bool> quickSourceRequested{false};
    std::atomic<int>  syncDelayNudge{0};  // +/- steps from '[' and ']' hotkeys
    std::atomic<bool> shutdownRequested{false};

    // Game progress sync: the script thread queues hashes the game reports as found,
    // the overlay thread turns them into collected markers.
    std::atomic<bool> gameSyncEnabled{true};
    std::mutex foundMtx;
    std::vector<uint32_t> foundHashes;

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
    std::vector<std::vector<ProbeBlip>> serviceBlipScans;

    void pushServiceBlips(const std::vector<ProbeBlip>& blips) {
        std::lock_guard<std::mutex> lk(serviceBlipMtx);
        serviceBlipScans.push_back(blips);
    }
    std::vector<std::vector<ProbeBlip>> takeServiceBlips() {
        std::lock_guard<std::mutex> lk(serviceBlipMtx);
        std::vector<std::vector<ProbeBlip>> scans;
        scans.swap(serviceBlipScans);
        return scans;
    }

    // The overlay thread publishes the marker targets, the script thread keeps their game blips.
    struct MinimapTarget {
        uint64_t id = 0;
        double wx = 0.0;
        double wy = 0.0;
        uint32_t style = 0;   // style hash, 0: the default style
        uint32_t sprite = 0;  // sprite hash, 0: the style's own icon
        int rule = -1;        // index of the icon rule, for the log
        uint32_t label = 0;   // text key of the game's card, 0: none
        bool mapOnly = false; // kept off the minimap (game pins)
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
    std::vector<PinIcon> pinIconsAsked;
    uint64_t pinIconMade = 0;
    std::unordered_map<int, uint32_t> pinIconSprites;  // category id -> sprite hash, of pinIconMade

    uint64_t askPinIcons(std::vector<PinIcon>&& icons) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        pinIconsAsked = std::move(icons);
        return ++pinIconAsked;
    }
    // True (and out filled) when new icons were asked since seen
    bool takePinIconsAsked(uint64_t& seen, std::vector<PinIcon>& out) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        if (seen == pinIconAsked) return false;
        seen = pinIconAsked;
        out = pinIconsAsked;
        return true;
    }
    void setPinIconsMade(uint64_t asked, std::unordered_map<int, uint32_t>&& sprites) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        pinIconMade = asked;
        pinIconSprites = std::move(sprites);
    }
    // The request the sprites answer, 0 before any
    uint64_t pinIconsMade(std::unordered_map<int, uint32_t>& out) {
        std::lock_guard<std::mutex> lk(pinIconMtx);
        out = pinIconSprites;
        return pinIconMade;
    }
    std::mutex minimapMtx;
    std::vector<MinimapTarget> minimapTargets;
    uint64_t minimapVersion = 0;
    bool minimapDimCollected = false;

    void setMinimapTargets(std::vector<MinimapTarget>&& targets, bool dimCollected = false) {
        std::lock_guard<std::mutex> lk(minimapMtx);
        minimapTargets = std::move(targets);
        minimapDimCollected = dimCollected;
        ++minimapVersion;
    }

    // True (and out filled) when the list changed since seenVersion.
    bool takeMinimapTargets(uint64_t& seenVersion, std::vector<MinimapTarget>& out, bool* dimCollected = nullptr) {
        std::lock_guard<std::mutex> lk(minimapMtx);
        if (seenVersion == minimapVersion) return false;
        seenVersion = minimapVersion;
        out = minimapTargets;
        if (dimCollected) *dimCollected = minimapDimCollected;
        return true;
    }

    // Acknowledged pause-map pins, including those still on the open map after a filter change.
    std::unordered_set<int64_t> liveMapGenieIds;
    uint64_t liveMapGenieVersion = 0;

    void setLiveMapGenieIds(std::unordered_set<int64_t>&& ids) {
        std::lock_guard<std::mutex> lk(minimapMtx);
        if (liveMapGenieIds == ids) return;
        liveMapGenieIds = std::move(ids);
        ++liveMapGenieVersion;
    }

    bool takeLiveMapGenieIds(uint64_t& seen, std::unordered_set<int64_t>& out) {
        std::lock_guard<std::mutex> lk(minimapMtx);
        if (seen == liveMapGenieVersion) return false;
        seen = liveMapGenieVersion;
        out = liveMapGenieIds;
        return true;
    }

    void pushFoundAt(uint32_t hash, double wx, double wy, std::vector<std::pair<double, double>> trail = {}) {
        std::lock_guard<std::mutex> lk(foundMtx);
        foundAt.push_back({hash, wx, wy, std::move(trail)});
    }

    void takeFoundAt(std::vector<FoundAt>& out) {
        std::lock_guard<std::mutex> lk(foundMtx);
        out.insert(out.end(), foundAt.begin(), foundAt.end());
        foundAt.clear();
    }

    void pushFound(uint32_t hash) {
        std::lock_guard<std::mutex> lk(foundMtx);
        foundHashes.push_back(hash);
    }

    void takeFound(std::vector<uint32_t>& out) {
        std::lock_guard<std::mutex> lk(foundMtx);
        out.insert(out.end(), foundHashes.begin(), foundHashes.end());
        foundHashes.clear();
    }

    // The game's 100% checklist, read by the script thread for the menu
    std::mutex progressMtx;
    GameProgress gameProgress;

    void setGameProgress(const GameProgress& p) {
        std::lock_guard<std::mutex> lk(progressMtx);
        gameProgress = p;
    }

    GameProgress readGameProgress() {
        std::lock_guard<std::mutex> lk(progressMtx);
        return gameProgress;
    }

    void updateTelemetry(const PlayerTelemetry& t) {
        std::lock_guard<std::mutex> lk(telemetryMtx);
        telemetry = t;
    }

    void clearTargetTelemetry() {
        std::lock_guard<std::mutex> lock(telemetryMtx);
        telemetry.waypoint = {};
        telemetry.targetMarker = {};
    }

    PlayerTelemetry readTelemetry() {
        std::lock_guard<std::mutex> lk(telemetryMtx);
        return telemetry;
    }

    bool requestTeleport(double wx, double wy, const std::string& label,
                         const std::string& notReadyText, const std::string& failedText,
                         const std::string& doneFormat) {
        std::lock_guard<std::mutex> lk(tpMtx);
        if (!tpGate.accept(GetTickCount64())) return false;
        tpReq.pending = true;
        tpReq.wx = wx;
        tpReq.wy = wy;
        tpReq.label = label;
        tpReq.notReadyText = notReadyText;
        tpReq.failedText = failedText;
        tpReq.doneFormat = doneFormat;
        return true;
    }

    void finishTeleport() {
        std::lock_guard<std::mutex> lk(tpMtx);
        tpGate.finish(GetTickCount64());
    }

    bool takeTeleport(TeleportRequest& out) {
        std::lock_guard<std::mutex> lk(tpMtx);
        if (!tpReq.pending) return false;
        out = std::move(tpReq);
        tpReq.pending = false;
        return true;
    }
};

}  // namespace lmap
