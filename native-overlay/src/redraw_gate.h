#pragma once
#include <string>
#include "app_state.h"

namespace lmap {

// Keep a still map picture until the hover popup or pin projection changes.
class RedrawGate {
public:
    // Nothing is presented while the map is still, so a lost graphics device would go unseen and the
    // pins stay gone until the next move: drawn again now and then, whatever happens
    static constexpr double kSafetySec = 5.0;

    bool needed(double nowSec, const OverlayAppState& st, const PlayerTelemetry& tel, int viewW, int viewH) {
        const bool live = !st.nativeMap.active || st.menuOpen || st.cfg.cursorProbe > 0;
        Picture now = live ? Picture{} : picture(st, tel, viewW, viewH);
        if (!live && m_valid && now == m_last && nowSec - m_drawnSec < kSafetySec) return false;
        m_valid = !live;  // after a live picture, the next still one is drawn at least once
        m_last = std::move(now);
        m_drawnSec = nowSec;
        return true;
    }

    // The window was hidden, resized or its graphics were made again: nothing of it can be relied on
    void reset() { m_valid = false; }

private:
    struct Picture {
        Mat4Col camera{};
        float zPlane = 0.0f, vpW = 0.0f, vpH = 0.0f;
        int viewW = 0, viewH = 0;
        MarkerRef hovered;
        float popupX = 0.0f, popupY = 0.0f;
        bool fadedOut = false, telValid = false, collected = false;
        bool overlayEnabled = false;
        PinInfo pinInfo = PinInfo::Simple;
        UINT teleportKey = 0;
        double playerX = 0.0, playerY = 0.0;
        double offsetX = 0.0, offsetY = 0.0;
        std::string language;

        bool operator==(const Picture& o) const {
            return camera.equals(o.camera) && zPlane == o.zPlane && vpW == o.vpW && vpH == o.vpH &&
                   viewW == o.viewW && viewH == o.viewH && hovered == o.hovered && pinInfo == o.pinInfo &&
                   fadedOut == o.fadedOut && overlayEnabled == o.overlayEnabled &&
                   offsetX == o.offsetX && offsetY == o.offsetY && popupX == o.popupX && popupY == o.popupY &&
                   telValid == o.telValid && playerX == o.playerX && playerY == o.playerY &&
                   collected == o.collected && teleportKey == o.teleportKey && language == o.language;
        }
    };

    static Picture picture(const OverlayAppState& st, const PlayerTelemetry& tel, int viewW, int viewH) {
        Picture p;
        p.camera = st.nativeMap.fullComposite;
        p.zPlane = st.nativeMap.zPlane;
        p.vpW = st.nativeMap.vpW;
        p.vpH = st.nativeMap.vpH;
        p.viewW = viewW;
        p.viewH = viewH;
        p.fadedOut = tel.screenFadedOut;
        p.overlayEnabled = st.cfg.overlayEnabled;
        p.offsetX = st.cfg.offsetWx;
        p.offsetY = st.cfg.offsetWy;
        p.pinInfo = st.cfg.pinInfo;
        p.hovered = st.hoveredMarker;
        if (p.pinInfo == PinInfo::Full && p.hovered.valid()) {
            p.popupX = st.cfg.popup.x;
            p.popupY = st.cfg.popup.y;
            p.telValid = tel.valid;
            p.playerX = tel.wx;
            p.playerY = tel.wy;
            p.collected = st.data.isCollected(p.hovered);
            p.teleportKey = st.cfg.quickTeleportKey;
            p.language = st.cfg.uiLanguage;
        }
        return p;
    }

    Picture m_last;
    bool m_valid = false;
    double m_drawnSec = 0.0;
};

}  // namespace lmap
