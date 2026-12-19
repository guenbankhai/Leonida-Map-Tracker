#pragma once
#include <windows.h>
#include <functional>
#include <optional>
#include <unordered_map>
#include <span>
#include "app_state.h"

namespace lmap {

// One press of a key, seen by looking at its state now and then.
class KeyPress {
public:
    bool pressed(bool down) {
        const bool fired = down && !m_down;
        m_down = down;
        return fired;
    }
    // Not looked at for a while: a key held since then is not a new press. The key that has just closed
    // the menu is still down at the next look, and used to open it again.
    void ignoreHeld() { m_down = true; }

private:
    bool m_down = false;
};

// The same press reaches the mod by two ways, ViceHook's handler and its own look at the keyboard, in
// either order: the second one to bring it is ignored, or a menu just opened would close at once.
class KeyWays {
public:
    enum Way { ViceHook = 0, Own = 1 };
    bool take(Way way, double nowSec) {
        if (nowSec - m_last[1 - way] < 0.25) return false;
        m_last[way] = nowSec;
        return true;
    }

private:
    double m_last[2] = {-1.0, -1.0};
};

// Keys of the menu that go on while held; the others act once, or a held menu key closes what it opened
inline bool repeatsWhileHeld(WPARAM vk) {
    return vk == VK_OEM_4 || vk == VK_OEM_6;
}

// Windows' cursor can be followed on the map: shown, and not held in one place (a port holds it in the
// centre for the camera, with a clip of a pixel or a few).
bool windowsCursorUsable(bool showing, bool hasPicture, const RECT& clip);
bool windowsCursorUsableNow();

// The place of the game's own map cursor in the view, when that is the one the mouse moves: Windows' cursor
// cannot be followed, and the game's is off the centre, where a controller leaves it.
bool steeredMapCursor(const NativeMapSnapshot& map, bool windowsCursorOk, float viewW, float viewH, float& x, float& y);

MarkerRef pickProjectedPin(std::span<const ProjectedPin> pins, float sx, float sy,
                           float minRadius = 0.0f, MarkerRef previous = {});
MarkerRef resolveFocusedPin(uint32_t handle, const std::unordered_map<uint32_t, MarkerRef>& pins);
// An engaged result can be an empty marker when the game focuses empty map or another blip.
MarkerRef pickMapHover(std::optional<MarkerRef> gameFocus, std::span<const ProjectedPin> pins,
                       bool overMap, float sx, float sy, MarkerRef previous);

class InputController {
public:
    using ToggleMenuFn = std::function<void(bool open)>;

    void setCallbacks(ToggleMenuFn onToggleMenu) {
        m_onToggleMenu = std::move(onToggleMenu);
    }

    // Per-frame update: selects the map hover before processing its hotkeys.
    void updateFrame(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel,
                     HWND gameHwnd, float dpi, double dt, std::optional<MarkerRef> gameFocus);

    // Win32 handlers (active while Control Menu is open)
    void onMouseMove(OverlayAppState& st, float x, float y);
    void onLButtonDown(OverlayAppState& st, SharedBridge& bridge, float x, float y);
    void onLButtonUp(OverlayAppState& st);
    bool draggingPanel() const { return m_draggedPanel != DraggedPanel::None; }
    void onMouseWheel(OverlayAppState& st, float x, float y, int delta);
    void onKeyDown(OverlayAppState& st, SharedBridge& bridge, WPARAM vk);

private:
    void executeButton(OverlayAppState& st, SharedBridge& bridge, int btnId);
    void activateMenuRow(OverlayAppState& st, SharedBridge& bridge, int rowIdx, bool toggleGroupBox);
    void nudgeSyncDelay(OverlayAppState& st, int steps);
    void performQuickCollect(OverlayAppState& st);
    void performTeleport(OverlayAppState& st, SharedBridge& bridge, MarkerRef target);
    void captureKey(OverlayAppState& st, UINT vk);
    void endCapture(OverlayAppState& st);

    ToggleMenuFn m_onToggleMenu;

    enum class DraggedPanel { None, Popup };
    DraggedPanel m_draggedPanel = DraggedPanel::None;
    // Map selector: the mouse moves it, or the controller pans the map under it (it then sits on the
    // map's pan target). Controller mode starts when the map pans with the mouse still, and ends when
    // the mouse moves.
    bool m_padSelector = false;
    bool m_haveSelectorRef = false;
    bool m_steeredLogged = false;
    POINT m_lastMouseScreen{};
    float m_lastTargetX = 0.0f;
    float m_lastTargetY = 0.0f;
    float m_dragOffsetX = 0.0f;
    float m_dragOffsetY = 0.0f;

    KeyPress m_prevMenuKey;
    KeyPress m_prevOverlayKey;
    KeyPress m_prevCollectKey;
    KeyPress m_prevTeleportKey;
    KeyPress m_prevSyncMinusKey;
    KeyPress m_prevSyncPlusKey;
    KeyWays m_waysMenu;
    KeyWays m_waysOverlay;
    KeyWays m_waysCollect;
    KeyWays m_waysTeleport;
    KeyWays m_waysSync;
};

}  // namespace lmap
