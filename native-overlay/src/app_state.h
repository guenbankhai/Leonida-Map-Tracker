#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include "config.h"
#include "map_data.h"
#include "native_map_cam.h"
#include "shared_state.h"
#include "ui_strings.h"

namespace lmap {

struct MenuListRow {
    enum class Kind { Group, Category, SettingItem };
    Kind kind = Kind::Group;
    int groupIdx = -1;
    int catIdx = -1;
    int settingId = 0;
};

struct HitButton {
    int id = 0;
    D2D1_RECT_F rect{};
};

enum ButtonId : int {
    BTN_CLOSE_MENU = 1,
    BTN_LANG_TOGGLE,
    BTN_SETTINGS,
    BTN_RESET_POPUP,
    SET_COLLECTED_DISPLAY,
    SET_TELEPORT_KEY,
    SET_PIN_INFO,
    SET_TARGET_MARKER,
    SET_OVERLAY_ENABLED,
    SET_GAME_SYNC,
    SET_COLLECT_SOUND,
    SET_AUTO_SYNC,
    SET_SYNC_DELAY_MINUS,
    SET_SYNC_DELAY_PLUS,
    SET_OFFSET_X_MINUS,
    SET_OFFSET_X_PLUS,
    SET_OFFSET_Y_MINUS,
    SET_OFFSET_Y_PLUS,
    SET_OFFSET_RESET,
    SET_KEYS_RESET,
    SET_RESYNC,
    SET_PROGRESS_RESET,
    SET_KEY_0 = 40,
    BTN_PIN_MODE_0 = 50,
};

// At the probe's viewport scale, 36 DIPs is about 68 game cursor pixels.
inline constexpr float kFallbackHoverRadius = 36.0f;
inline constexpr float kFallbackHoverRelease = 12.0f;

struct ProjectedPin {
    MarkerRef ref{};
    float sx = 0.0f;
    float sy = 0.0f;
    float hitRadius = 0.0f;
};

struct OverlayAppState {
    std::filesystem::path baseDir;
    std::filesystem::path iniPath;
    Config cfg;
    Translations texts;  // interface texts of cfg.uiLanguage over the built-in English
    MapDataStore data;

    // Live native world map camera snapshot (updated at display refresh rate)
    NativeMapSnapshot nativeMap;
    int autoSyncDelayMs = 40;  // measured delay, never written over the player's own setting

    int syncDelayMs() const { return cfg.autoSync ? autoSyncDelayMs : cfg.syncDelayMs; }

    // Viewport geometry (DIPs)
    float viewW = 1920.0f;
    float viewH = 1080.0f;
    D2D1_RECT_F menuRect{};
    D2D1_RECT_F listRect{};
    float listRowHeight = 31.0f;
    float groupToggleLeft = 0.0f;
    D2D1_RECT_F popupPreviewRect{};
    float popupPreviewMargin = 0.0f;
    std::vector<HitButton> buttons;

    // Projected pins cached each frame for instant hover picking
    std::vector<ProjectedPin> visiblePins;
    std::unordered_set<int64_t> liveGamePinIds;

    bool menuOpen = false;
    bool settingsShown = false;
    PinStatus pinStatus;
    ResyncStatus resyncStatus = ResyncStatus::Idle;
    bool unsupportedGame = false;

    // Live cursor position in overlay DIPs (tracked even when click-through!)
    float mouseX = 0.0f;
    float mouseY = 0.0f;

    MarkerRef hoveredMarker;

    float listScroll = 0.0f;
    float listMaxScroll = 0.0f;
    std::vector<MenuListRow> menuRows;

    int keyCapture = -1;
    double keyQuietUntil = 0.0;
    double animTime = 0.0;
    const char* keyCaptureHint = "input.key_press";

    bool hotkeysSuppressed() const { return keyCapture >= 0 || animTime < keyQuietUntil; }

    std::wstring actionLabel(KeyAction action) const { return Config::keyLabel(cfg.keyNameOf(action)); }

    MarkerRef waypointTarget;
    TargetMarkerScreen targetMarkerScreen;
    std::vector<TargetMarkerScreen> treasureMarkerScreens;

    void markerWorldPos(const Marker& m, double& wx, double& wy) const {
        wx = m.wx + (m.positionOverridden ? 0.0 : cfg.offsetWx);
        wy = m.wy + (m.positionOverridden ? 0.0 : cfg.offsetWy);
    }

    mutable uint64_t configRevision = 0;
    void saveConfig() const { ++configRevision; cfg.save(iniPath, data.writer); }

    void saveFilters() const {
        if (!data.filtersPath.empty()) data.saveFilters(data.filtersPath);
    }

    std::filesystem::path langDir() const { return baseDir / "data" / "lang"; }

    // The language after the current one among the files of data/lang (sorted by code)
    std::string nextLanguage() const {
        const auto codes = Translations::availableCodes(langDir());
        if (codes.empty()) return cfg.uiLanguage;
        // Compared without case: "pt-BR" in the .ini is the file "pt-br.txt"
        auto lower = [](std::string s) {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        };
        const std::string current = lower(cfg.uiLanguage);
        for (const auto& code : codes) {
            if (lower(code) > current) return code;
        }
        return codes.front();
    }

    void setLanguage(const std::string& code) {
        cfg.uiLanguage = code;
        texts.load(langDir(), code);
        data.applyMarkerLanguage(baseDir / "data", code);
        saveConfig();
    }

    void rebuildMenuRows() {
        menuRows.clear();
        if (settingsShown) {
            constexpr int settings[] = {SET_OVERLAY_ENABLED, SET_KEY_0, SET_KEY_0 + 1, SET_KEY_0 + 2, SET_KEYS_RESET,
                                        SET_GAME_SYNC, SET_RESYNC, SET_PROGRESS_RESET, SET_COLLECT_SOUND, SET_AUTO_SYNC,
                                        SET_SYNC_DELAY_PLUS, SET_OFFSET_X_PLUS, SET_OFFSET_Y_PLUS, SET_OFFSET_RESET};
            for (int id : settings) {
                MenuListRow row;
                row.kind = MenuListRow::Kind::SettingItem;
                row.settingId = id;
                menuRows.push_back(row);
            }
            return;
        }
        // The groups of the shown pin mode, each with its categories of that mode when open
        const Dataset& ds = data.mapgenie;
        for (int gi = 0; gi < static_cast<int>(ds.groups.size()); ++gi) {
            std::vector<int> cats;
            for (int ci : ds.groups[gi].categoryIndices) {
                if (ds.categories[ci].pinMode == cfg.pinMode) cats.push_back(ci);
            }
            if (cats.empty()) continue;
            MenuListRow gr;
            gr.kind = MenuListRow::Kind::Group;
            gr.groupIdx = gi;
            menuRows.push_back(gr);
            if (!ds.groups[gi].expanded) continue;
            for (int ci : cats) {
                MenuListRow cr = gr;
                cr.kind = MenuListRow::Kind::Category;
                cr.catIdx = ci;
                menuRows.push_back(cr);
            }
        }
        for (int id : {SET_COLLECTED_DISPLAY, SET_TELEPORT_KEY, SET_PIN_INFO, SET_TARGET_MARKER}) {
            MenuListRow r;
            r.kind = MenuListRow::Kind::SettingItem;
            r.settingId = id;
            menuRows.push_back(r);
        }
    }
};

}  // namespace lmap
