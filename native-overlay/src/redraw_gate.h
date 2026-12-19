#pragma once
#include <cmath>
#include <string>
#include "app_state.h"

namespace lmap {

inline bool overlayHasPicture(const OverlayAppState& st, bool faded = false) {
    if (st.menuOpen) return true;
    if (faded) return false;
    if (!st.nativeMap.active) return st.targetMarkerScreen.visible || !st.treasureMarkerScreens.empty();
    return st.cfg.cursorProbe > 0 || (st.cfg.overlayEnabled && st.cfg.pinInfo == PinInfo::Full &&
                                      st.hoveredMarker.valid());
}

class RedrawGate {
public:
    bool needed(const OverlayAppState& st, const PlayerTelemetry& tel, int viewW, int viewH) {
        Picture next;
        next.viewW = viewW;
        next.viewH = viewH;
        next.menu = st.menuOpen;
        next.probe = st.nativeMap.active && st.cfg.cursorProbe > 0 && !tel.screenFadedOut;
        next.overlayEnabled = st.cfg.overlayEnabled;
        next.faded = tel.screenFadedOut;
        if (next.menu) {
            next.mapOpen = st.nativeMap.active;
            next.config = st.configRevision;
            next.filters = st.data.filtersRevision;
            next.progress = st.data.collectedRevision;
            next.syncDelay = st.syncDelayMs();
            next.pinStatus = st.pinStatus;
            next.mouseX = st.mouseX;
            next.mouseY = st.mouseY;
        } else if (next.probe) {
            next.camera = st.nativeMap.fullComposite;
            next.probeX = st.nativeMap.targetX;
            next.probeY = st.nativeMap.targetY;
        }
        if (!next.menu && !tel.screenFadedOut) {
            if (!st.nativeMap.active) {
                for (const auto& treasure : st.treasureMarkerScreens)
                    next.treasures.emplace_back(treasure.x, treasure.y);
            }
            if (!st.nativeMap.active && st.targetMarkerScreen.visible) {
                next.marker = true;
                next.markerX = st.targetMarkerScreen.x;
                next.markerY = st.targetMarkerScreen.y;
                next.markerMeters = std::lround(st.targetMarkerScreen.distance);
                next.markerRevision = st.targetMarkerScreen.revision;
            } else if (st.nativeMap.active && st.cfg.overlayEnabled && st.cfg.pinInfo == PinInfo::Full) {
                next.hovered = st.hoveredMarker;
                if (const auto* marker = st.data.getMarker(next.hovered)) {
                    next.popupX = st.cfg.popup.x;
                    next.popupY = st.cfg.popup.y;
                    next.collected = marker->collectedCached;
                    next.teleportKey = st.cfg.quickTeleportKey;
                    next.language = st.cfg.uiLanguage;
                    if (tel.valid) {
                        double wx, wy;
                        st.markerWorldPos(*marker, wx, wy);
                        const auto meters = std::hypot(wx - tel.wx, wy - tel.wy);
                        next.popupKm = meters >= 1000.0;
                        next.popupDistance = std::nearbyint(next.popupKm ? meters / 10.0 : meters);
                    }
                }
            }
        }
        if (m_valid && next == m_last) return false;
        m_last = std::move(next);
        m_valid = true;
        return true;
    }

    void reset() { m_valid = false; }

private:
    struct Picture {
        Mat4Col camera{};
        PinStatus pinStatus;
        int viewW = 0, viewH = 0, syncDelay = 0;
        bool menu = false, mapOpen = false, faded = false, probe = false, marker = false, collected = false;
        bool overlayEnabled = false, popupKm = false;
        float mouseX = 0.0f, mouseY = 0.0f, markerX = 0.0f, markerY = 0.0f, popupX = 0.0f, popupY = 0.0f;
        uint64_t config = 0, filters = 0, progress = 0, markerRevision = 0;
        long markerMeters = 0;
        UINT teleportKey = 0;
        MarkerRef hovered{};
        double probeX = 0.0, probeY = 0.0, popupDistance = -1.0;
        std::string language;
        std::vector<std::pair<float, float>> treasures;

        bool operator==(const Picture& o) const {
            return viewW == o.viewW && viewH == o.viewH && menu == o.menu && mapOpen == o.mapOpen && faded == o.faded &&
                   overlayEnabled == o.overlayEnabled && config == o.config && filters == o.filters &&
                   progress == o.progress && pinStatus == o.pinStatus && syncDelay == o.syncDelay && mouseX == o.mouseX && mouseY == o.mouseY &&
                   probe == o.probe && camera.equals(o.camera) && probeX == o.probeX && probeY == o.probeY &&
                   marker == o.marker && markerX == o.markerX && markerY == o.markerY &&
                   markerMeters == o.markerMeters && markerRevision == o.markerRevision &&
                   hovered == o.hovered && popupX == o.popupX && popupY == o.popupY && language == o.language &&
                   collected == o.collected && teleportKey == o.teleportKey && popupKm == o.popupKm &&
                   popupDistance == o.popupDistance && treasures == o.treasures;
        }
    };
    Picture m_last;
    bool m_valid = false;
};

}  // namespace lmap
