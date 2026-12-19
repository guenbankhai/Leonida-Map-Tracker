#include "input_controller.h"
#include "collect_notice.h"
#include "vicehook_dyn.h"
#include <algorithm>
#include <cmath>

namespace lmap {

namespace {
bool ptInRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

bool overPopupPreview(const OverlayAppState& st, float x, float y) {
    const auto& popup = st.popupPreviewRect;
    return st.menuOpen && popup.right > popup.left && ptInRect(popup, x, y);
}

const wchar_t* tr(const OverlayAppState& st, const char* key) {
    return st.texts.text(key);
}

}  // namespace

bool windowsCursorUsable(bool showing, bool hasPicture, const RECT& clip) {
    return showing && hasPicture && (clip.right - clip.left > 8 || clip.bottom - clip.top > 8);
}

bool windowsCursorUsableNow() {
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    RECT clip{};
    // Not known: taken as usable, the way it always was
    return !GetCursorInfo(&cursor) || !GetClipCursor(&clip) ||
           windowsCursorUsable((cursor.flags & CURSOR_SHOWING) != 0, cursor.hCursor != nullptr, clip);
}

bool steeredMapCursor(const NativeMapSnapshot& map, bool windowsCursorOk, float viewW, float viewH, float& x, float& y) {
    if (windowsCursorOk || !map.active || map.vpW <= 1.0f || map.vpH <= 1.0f) return false;
    if (map.cursorX == 0.0f && map.cursorY == 0.0f) return false;  // never set
    const float nx = map.cursorX / map.vpW, ny = map.cursorY / map.vpH;
    if (!(nx >= 0.0f && nx <= 1.0f && ny >= 0.0f && ny <= 1.0f)) return false;
    if (std::fabs(nx - 0.5f) < 0.002f && std::fabs(ny - 0.5f) < 0.002f) return false;
    x = nx * viewW;
    y = ny * viewH;
    return true;
}

MarkerRef pickProjectedPin(std::span<const ProjectedPin> pins, float sx, float sy,
                           float minRadius, MarkerRef previous) {
    MarkerRef best{}, sticky{};
    float bestD2 = 0.0f;
    for (const auto& pin : pins) {
        const float dx = pin.sx - sx;
        const float dy = pin.sy - sy;
        const float d2 = dx * dx + dy * dy;
        const float radius = std::max(pin.hitRadius, minRadius);
        const float releaseRadius = radius + kFallbackHoverRelease;
        if (pin.ref == previous && d2 <= releaseRadius * releaseRadius) sticky = previous;
        if (d2 <= radius * radius && (!best.valid() || d2 < bestD2)) {
            bestD2 = d2;
            best = pin.ref;
        }
    }
    return best.valid() ? best : sticky;
}

MarkerRef resolveFocusedPin(uint32_t handle, const std::unordered_map<uint32_t, MarkerRef>& pins) {
    if (handle == 0) return {};
    const auto found = pins.find(handle);
    return found == pins.end() ? MarkerRef{} : found->second;
}

MarkerRef pickMapHover(std::optional<MarkerRef> gameFocus, std::span<const ProjectedPin> pins,
                       bool overMap, float sx, float sy, MarkerRef previous) {
    if (gameFocus) return *gameFocus;
    if (!overMap) return {};
    return pickProjectedPin(pins, sx, sy, kFallbackHoverRadius, previous);
}

void InputController::nudgeSyncDelay(OverlayAppState& st, int steps) {
    if (steps == 0) return;
    // From the delay in use: a manual step takes over from the automatic one without a jump
    st.cfg.syncDelayMs = std::clamp(st.syncDelayMs() + steps * 5, -50, 150);
    st.cfg.autoSync = false;
    st.saveConfig();
}

void InputController::performQuickCollect(OverlayAppState& st) {
    const MarkerRef target = st.hoveredMarker;
    const Marker* marker = st.data.getMarker(target);
    if (!marker || !st.liveGamePinIds.contains(marker->id)) return;
    bool nowC = st.data.toggleCollected(target);
    std::wstring prefix = nowC ? tr(st, "input.collected")
                               : tr(st, "input.unmarked");
    const std::wstring msg = prefix + marker->displayTitle();
    vh::notify(MapDataStore::wideToUtf8(msg));
}

void InputController::performTeleport(OverlayAppState& st, SharedBridge& bridge, MarkerRef target) {
    if (!target.valid()) return;
    if (st.unsupportedGame) {  // the ground and collision functions were only checked on the known build
        vh::notify(MapDataStore::wideToUtf8(tr(st, "game.unsupported")));
        return;
    }
    if (const Marker* m = st.data.getMarker(target)) {
        double wx = 0.0, wy = 0.0;
        st.markerWorldPos(*m, wx, wy);
        if (!bridge.requestTeleport(wx, wy,
                                    MapDataStore::wideToUtf8(tr(st, "teleport.not_ready")),
                                    MapDataStore::wideToUtf8(tr(st, "teleport.failed")))) return;
    }
}

void InputController::executeButton(OverlayAppState& st, SharedBridge& bridge, int btnId, HWND owner) {
    if (btnId >= BTN_PIN_MODE_0 && btnId < BTN_PIN_MODE_0 + Config::kPinModes) {
        st.cfg.pinMode = btnId - BTN_PIN_MODE_0;
        st.settingsShown = false;
        st.listScroll = 0.0f;
        st.saveConfig();
        return;
    }
    if (btnId == SET_COLLECTED_DISPLAY) {
        st.cfg.collectedDisplay = st.cfg.collectedDisplay == CollectedDisplay::Dim
            ? CollectedDisplay::Hide : CollectedDisplay::Dim;
        st.saveConfig();
        return;
    }
    if (btnId == SET_PIN_INFO) {
        st.cfg.pinInfo = st.cfg.pinInfo == PinInfo::Full ? PinInfo::Simple : PinInfo::Full;
        st.saveConfig();
        return;
    }
    if (btnId == SET_TARGET_MARKER) {
        st.cfg.targetMarker = !st.cfg.targetMarker;
        st.saveConfig();
        return;
    }
    if (btnId == BTN_RESET_POPUP) {
        st.cfg.popup = {};
        st.saveConfig();
        return;
    }
    if (btnId == SET_TELEPORT_KEY) {
        if (st.cfg.quickTeleportKey != 0) {
            st.cfg.setKey(KeyAction::Teleport, 0);
            st.saveConfig();
            return;
        }
        st.keyCapture = static_cast<int>(KeyAction::Teleport);
        captureKey(st, 'G');
        if (st.keyCapture >= 0) {
            st.settingsShown = true;
            st.listScroll = 0.0f;
        }
        return;
    }
    if (btnId >= SET_KEY_0 && btnId < SET_KEY_0 + kKeyActions) {
        st.keyCapture = btnId - SET_KEY_0;
        st.keyCaptureHint = "input.key_press";
        return;
    }
    switch (btnId) {
        case BTN_CLOSE_MENU:
            if (m_onToggleMenu) m_onToggleMenu(false);
            break;
        case BTN_LANG_TOGGLE:
            st.setLanguage(st.nextLanguage());
            break;
        case BTN_SETTINGS:
            st.settingsShown = !st.settingsShown;
            st.listScroll = 0.0f;
            break;
        case SET_OVERLAY_ENABLED:
            st.cfg.overlayEnabled = !st.cfg.overlayEnabled;
            st.saveConfig();
            break;
        case SET_GAME_SYNC:
            st.cfg.gameSync = !st.cfg.gameSync;
            bridge.gameSyncEnabled.store(st.cfg.gameSync, std::memory_order_relaxed);
            st.saveConfig();
            break;
        case SET_RESYNC:
            bridge.resync.request();
            break;
        case SET_PROGRESS_RESET:
            if (MessageBoxW(owner, tr(st, "ui.progress_reset_warning"), tr(st, "ui.progress_reset"),
                            MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES) {
                if (st.data.resetProgress()) bridge.requestProgressReset();
                else vh::notify(MapDataStore::wideToUtf8(tr(st, "ui.progress_reset_failed")));
            }
            break;
        case SET_KEYS_RESET:
            st.cfg.resetKeys();
            st.saveConfig();
            break;
        case SET_COLLECT_SOUND:
            st.cfg.collectSound = !st.cfg.collectSound;
            if (st.cfg.collectSound) playCollectChime();  // heard when switched on
            st.saveConfig();
            break;
        case SET_SYNC_DELAY_MINUS:
            nudgeSyncDelay(st, -1);
            break;
        case SET_SYNC_DELAY_PLUS:
            nudgeSyncDelay(st, 1);
            break;
        case SET_AUTO_SYNC:
            st.cfg.autoSync = !st.cfg.autoSync;
            st.saveConfig();
            break;
        case SET_OFFSET_X_PLUS:
            st.cfg.offsetWx = std::clamp(st.cfg.offsetWx + 10.0, -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_X_MINUS:
            st.cfg.offsetWx = std::clamp(st.cfg.offsetWx - 10.0, -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_Y_PLUS:
            st.cfg.offsetWy = std::clamp(st.cfg.offsetWy + 10.0, -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_Y_MINUS:
            st.cfg.offsetWy = std::clamp(st.cfg.offsetWy - 10.0, -500.0, 500.0);
            st.saveConfig();
            break;
        case SET_OFFSET_RESET:
            st.cfg.offsetWx = 0.0;
            st.cfg.offsetWy = 0.0;
            st.cfg.autoSync = false;
            st.cfg.syncDelayMs = 40;
            st.saveConfig();
            break;
        default:
            break;
    }
}

void InputController::activateMenuRow(OverlayAppState& st, SharedBridge& bridge,
                                      int rowIdx, bool toggleGroupBox, HWND owner) {
    if (rowIdx < 0 || rowIdx >= static_cast<int>(st.menuRows.size())) return;
    const auto& row = st.menuRows[rowIdx];
    auto& ds = st.data.mapgenie;

    if (row.kind == MenuListRow::Kind::Group) {
        if (toggleGroupBox) {
            ds.toggleGroup(row.groupIdx, st.cfg.pinMode);
            st.saveFilters();
        } else {
            ds.groups[row.groupIdx].expanded = !ds.groups[row.groupIdx].expanded;
        }
    } else if (row.kind == MenuListRow::Kind::Category) {
        auto& category = ds.categories[row.catIdx];
        category.enabled = !category.enabled;
        st.saveFilters();
    } else if (row.settingId != SET_SYNC_DELAY_PLUS && row.settingId != SET_OFFSET_X_PLUS &&
               row.settingId != SET_OFFSET_Y_PLUS) {
        executeButton(st, bridge, row.settingId, owner);
    }
}

void InputController::updateFrame(OverlayAppState& st, SharedBridge& bridge, const PlayerTelemetry& tel,
                                  HWND gameHwnd, float dpi, double dt, std::optional<MarkerRef> gameFocus) {
    st.animTime += dt;

    const auto closeMap = bridge.teleportCloseMap.exchange(0, std::memory_order_acq_rel);
    if (closeMap && st.nativeMap.active && closeMap - 1 == bridge.nativeMapCloses.load(std::memory_order_acquire) &&
        gameHwnd && (GetForegroundWindow() == gameHwnd || st.menuOpen)) {
        if (st.menuOpen && m_onToggleMenu) m_onToggleMenu(false);
        if (GetForegroundWindow() == gameHwnd) {
            INPUT press[2]{};
            press[0].type = press[1].type = INPUT_KEYBOARD;
            press[0].ki.wVk = press[1].ki.wVk = VK_ESCAPE;
            press[1].ki.dwFlags = KEYEVENTF_KEYUP;
            const UINT sent = SendInput(2, press, sizeof(INPUT));
            vh::log("Teleport: Escape fallback sent %u of 2 input events", sent);
        }
    }

    // 1. Handle keyboard requests queued from ViceHook keyboard handler
    const bool hotkeysEnabled = !st.hotkeysSuppressed();
    if (bridge.toggleMenuRequested.exchange(false) && hotkeysEnabled &&
        m_waysMenu.take(KeyWays::ViceHook, st.animTime)) {
        if (m_onToggleMenu) m_onToggleMenu(!st.menuOpen);
    }
    const bool hookCollect = bridge.quickCollectRequested.exchange(false);
    int syncSteps = bridge.syncDelayNudge.exchange(0);
    if (syncSteps != 0 && hotkeysEnabled && st.nativeMap.active && !st.menuOpen && m_waysSync.take(KeyWays::ViceHook, st.animTime)) {
        nudgeSyncDelay(st, syncSteps);
    }

    DWORD fgPid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &fgPid);
    bool ourProcFg = (fgPid == GetCurrentProcessId());
    const UINT requestedTeleportKey = bridge.quickTeleportRequested.exchange(0);
    const UINT teleportKey = st.cfg.quickTeleportKey;
    const bool teleportKeyDown = teleportKey != 0 && (GetAsyncKeyState(static_cast<int>(teleportKey)) & 0x8000) != 0;
    const bool ownTeleportPress = m_prevTeleportKey.pressed(teleportKeyDown);

    // The menu closed mid-drag (key press, focus loss): keep where the panel was dropped.
    if (draggingPanel() && !st.menuOpen) onLButtonUp(st);

    // 2. Resolve hover before handling the map hotkeys. Track the cursor for projection fallback.
    if (ourProcFg && st.nativeMap.active && st.cfg.overlayEnabled && !tel.screenFadedOut && !st.menuOpen && gameHwnd) {
        POINT screen{};
        const bool haveMouse = GetCursorPos(&screen) != FALSE;
        const bool mouseMoved = haveMouse && m_haveSelectorRef &&
                                (screen.x != m_lastMouseScreen.x || screen.y != m_lastMouseScreen.y);
        const bool mapPanned = m_haveSelectorRef &&
                               std::fabs(st.nativeMap.targetX - m_lastTargetX) + std::fabs(st.nativeMap.targetY - m_lastTargetY) > 0.5f;
        if (mouseMoved) m_padSelector = false;
        else if (mapPanned) m_padSelector = true;
        if (haveMouse) m_lastMouseScreen = screen;
        m_lastTargetX = st.nativeMap.targetX;
        m_lastTargetY = st.nativeMap.targetY;
        m_haveSelectorRef = haveMouse;

        bool cursorValid = true;
        float sx = 0.0f, sy = 0.0f;
        if (steeredMapCursor(st.nativeMap, windowsCursorUsableNow(), st.viewW, st.viewH, sx, sy)) {
            m_padSelector = false;
            st.mouseX = sx;
            st.mouseY = sy;
            if (!m_steeredLogged) {
                m_steeredLogged = true;
                vh::log("Map cursor: Windows' cursor is hidden or held, the game's own is followed (%.0f, %.0f of %.0fx%.0f)",
                        st.nativeMap.cursorX, st.nativeMap.cursorY, st.nativeMap.vpW, st.nativeMap.vpH);
            }
        } else if (m_padSelector &&
            st.nativeMap.projectWorldToDip(st.nativeMap.targetX, st.nativeMap.targetY, st.viewW, st.viewH, sx, sy)) {
            st.mouseX = sx;
            st.mouseY = sy;
        } else {
            POINT pt = screen;
            cursorValid = haveMouse && ScreenToClient(gameHwnd, &pt);
            if (cursorValid) {
                st.mouseX = static_cast<float>(pt.x) * (96.0f / dpi);
                st.mouseY = static_cast<float>(pt.y) * (96.0f / dpi);
            }
        }
        const bool overMap = cursorValid && st.mouseX >= 0.0f && st.mouseX < st.viewW &&
                             st.mouseY >= 0.0f && st.mouseY < st.viewH;
        st.hoveredMarker = pickMapHover(gameFocus, st.visiblePins, overMap, st.mouseX, st.mouseY, st.hoveredMarker);
        const Marker* marker = st.data.getMarker(st.hoveredMarker);
        if (marker && !st.liveGamePinIds.contains(marker->id)) st.hoveredMarker = {};
        if (hookCollect && hotkeysEnabled && m_waysCollect.take(KeyWays::ViceHook, st.animTime)) performQuickCollect(st);
        const bool hookPress = teleportKey != 0 && teleportKey == requestedTeleportKey &&
                               m_waysTeleport.take(KeyWays::ViceHook, st.animTime);
        if (hotkeysEnabled && (hookPress || (ownTeleportPress && m_waysTeleport.take(KeyWays::Own, st.animTime)))) {
            performTeleport(st, bridge, st.hoveredMarker);
        }
    } else {
        st.hoveredMarker = {};
        m_padSelector = false;
        m_haveSelectorRef = false;
    }

    // 3. Fallback keyboard edge-detection when game window is foreground and menu is closed
    if (ourProcFg && !st.menuOpen && hotkeysEnabled) {
        auto keyEdge = [](UINT vk, KeyPress& key) -> bool {
            return key.pressed(vk != 0 && (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0);
        };
        if (keyEdge(st.cfg.menuKey, m_prevMenuKey) && m_waysMenu.take(KeyWays::Own, st.animTime)) {
            if (m_onToggleMenu) m_onToggleMenu(true);
        }
        if (st.nativeMap.active && keyEdge(st.cfg.quickCollectKey, m_prevCollectKey) && m_waysCollect.take(KeyWays::Own, st.animTime)) {
            performQuickCollect(st);
        }
        if (st.nativeMap.active && keyEdge(VK_OEM_4, m_prevSyncMinusKey) && m_waysSync.take(KeyWays::Own, st.animTime)) {
            nudgeSyncDelay(st, -1);
        }
        if (st.nativeMap.active && keyEdge(VK_OEM_6, m_prevSyncPlusKey) && m_waysSync.take(KeyWays::Own, st.animTime)) {
            nudgeSyncDelay(st, +1);
        }
    } else {
        for (KeyPress* key : {&m_prevMenuKey, &m_prevCollectKey,
                              &m_prevSyncMinusKey, &m_prevSyncPlusKey}) key->ignoreHeld();
    }
}

void InputController::endCapture(OverlayAppState& st) {
    st.keyCapture = -1;
    st.keyQuietUntil = st.animTime + 0.4;  // the same press may still come through ViceHook
}

void InputController::captureKey(OverlayAppState& st, UINT vk) {
    const auto action = static_cast<KeyAction>(st.keyCapture);
    switch (vk) {
        case VK_ESCAPE:
            return endCapture(st);
        case VK_BACK:
            if (action == KeyAction::Menu) break;  // nothing would open the menu any more
            st.cfg.setKey(action, 0);
            st.saveConfig();
            return endCapture(st);
        case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LWIN: case VK_RWIN: case VK_CAPITAL:
        case VK_RETURN: case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
        case VK_OEM_4: case VK_OEM_6:  // motion sync
            break;
        default:
            for (int i = 0; i < kKeyActions; ++i) {
                if (i == st.keyCapture || st.cfg.key(static_cast<KeyAction>(i)) != vk) continue;
                st.keyCaptureHint = "input.key_used";
                return;
            }
            st.cfg.setKey(action, vk);
            st.saveConfig();
            return endCapture(st);
    }
    st.keyCaptureHint = "input.key_refused";
}

void InputController::onMouseMove(OverlayAppState& st, float x, float y) {
    st.mouseX = x;
    st.mouseY = y;

    if (m_draggedPanel == DraggedPanel::Popup) {
        const auto& rect = st.popupPreviewRect;
        st.cfg.popup.move(x - m_dragOffsetX, y - m_dragOffsetY, st.viewW, st.viewH,
                          rect.right - rect.left, rect.bottom - rect.top, st.popupPreviewMargin);
    }
}

void InputController::onLButtonDown(OverlayAppState& st, SharedBridge& bridge, float x, float y, HWND owner) {
    st.mouseX = x;
    st.mouseY = y;
    if (st.keyCapture >= 0) endCapture(st);

    if (overPopupPreview(st, x, y)) {
        m_draggedPanel = DraggedPanel::Popup;
        m_dragOffsetX = x - st.popupPreviewRect.left;
        m_dragOffsetY = y - st.popupPreviewRect.top;
        return;
    }

    for (const auto& btn : st.buttons) {
        if (ptInRect(btn.rect, x, y)) {
            executeButton(st, bridge, btn.id, owner);
            return;
        }
    }

    if (ptInRect(st.listRect, x, y)) {
        float relY = (y - st.listRect.top) + st.listScroll;
        int rowIdx = static_cast<int>(relY / st.listRowHeight);
        if (rowIdx >= 0 && rowIdx < static_cast<int>(st.menuRows.size())) {
            const auto& row = st.menuRows[rowIdx];
            bool clickedGroupBadge = (row.kind == MenuListRow::Kind::Group && x >= st.groupToggleLeft);
            activateMenuRow(st, bridge, rowIdx, clickedGroupBadge, owner);
        }
        return;
    }

    if (!ptInRect(st.menuRect, x, y) && m_onToggleMenu) m_onToggleMenu(false);
}

void InputController::onLButtonUp(OverlayAppState& st) {
    if (!draggingPanel()) return;
    m_draggedPanel = DraggedPanel::None;
    st.saveConfig();
}

void InputController::onMouseWheel(OverlayAppState& st, float x, float y, int delta) {
    float notches = static_cast<float>(delta) / 120.0f;

    if (overPopupPreview(st, x, y)) return;

    if (ptInRect(st.menuRect, x, y)) {
        const float wheelStep = st.listRowHeight * 2.0f;
        st.listScroll = std::clamp(st.listScroll - notches * wheelStep, 0.0f, std::max(0.0f, st.listMaxScroll));
    }
}

void InputController::onKeyDown(OverlayAppState& st, WPARAM vk) {
    if (st.keyCapture >= 0) return captureKey(st, static_cast<UINT>(vk));
    if (st.animTime < st.keyQuietUntil) return;
    if (vk == VK_ESCAPE || (st.cfg.menuKey != 0 && vk == st.cfg.menuKey)) {
        if (vk != VK_ESCAPE && !m_waysMenu.take(KeyWays::Own, st.animTime)) return;
        if (m_onToggleMenu) m_onToggleMenu(false);
    } else if (vk != 0 && vk == st.cfg.quickCollectKey && st.nativeMap.active && st.cfg.overlayEnabled) {
        performQuickCollect(st);
    } else if (vk == VK_OEM_4 || vk == VK_OEM_6) {
        if (m_waysSync.take(KeyWays::Own, st.animTime)) nudgeSyncDelay(st, vk == VK_OEM_4 ? -1 : 1);
    }
}

}  // namespace lmap
