#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include "config.h"
#include "game_progress.h"
#include "map_data.h"
#include "native_map_cam.h"
#include "shared_state.h"
#include "ui_strings.h"

namespace lmap {

enum class MenuTab : int {
    Filters  = 0,  // 分类筛选
    Search   = 1,  // 搜索点位
    Settings = 2,  // 显示与校准
    Progress = 3,  // the game's 100% checklist
};

struct MenuListRow {
    enum class Kind { Section, Group, Category, SearchResult, SettingItem, ProgressGroup, ProgressItem };
    Kind kind = Kind::Group;
    MapSource source = MapSource::Gamersky;
    int groupIdx = -1;
    int catIdx = -1;
    int settingId = 0;
    int progressIdx = -1;  // group or line of the 100% checklist
    MarkerRef markerRef{};
};

struct HitButton {
    int id = 0;
    D2D1_RECT_F rect{};
};

enum ButtonId : int {
    BTN_NONE = 0,
    BTN_CLOSE_MENU = 1,
    BTN_TAB_FILTERS = 2,
    BTN_TAB_SEARCH = 3,
    BTN_TAB_SETTINGS = 4,
    BTN_LANG_TOGGLE = 5,
    BTN_TAB_PROGRESS = 6,

    // Source & filter presets
    BTN_SRC_GAMERSKY = 10,
    BTN_SRC_MAPGENIE = 11,
    BTN_SRC_BOTH = 12,
    BTN_PRESET_CORE = 13,
    BTN_PRESET_ALL = 14,
    BTN_PRESET_NONE = 15,
    BTN_HIDE_COLLECTED = 16,
    BTN_PRESET_PROGRESS = 17,

    // Search
    BTN_SEARCH_BOX = 20,
    BTN_SEARCH_CLEAR = 21,
    BTN_QUICK_TAG_0 = 22,
    BTN_QUICK_TAG_1 = 23,
    BTN_QUICK_TAG_2 = 24,
    BTN_QUICK_TAG_3 = 25,
    BTN_QUICK_TAG_4 = 26,

    // Detail card actions
    BTN_DETAIL_COLLECT = 30,
    BTN_DETAIL_TELEPORT = 31,
    BTN_DETAIL_UNPIN = 32,
    BTN_DETAIL_ALIGN_PLAYER = 33,

    // Settings items (clickable + keyboard adjustable)
    SET_OVERLAY_ENABLED = 40,
    SET_DETAIL_ON_HOVER = 41,
    SET_HIDE_COLLECTED = 42,
    SET_SHOW_BANNER = 43,
    SET_SHOW_NEARBY_HUD = 44,
    SET_ICON_SCALE = 45,
    SET_OVERLAY_OPACITY = 46,
    SET_SYNC_DELAY_MINUS = 47,
    SET_SYNC_DELAY_PLUS = 48,
    SET_OFFSET_X_MINUS = 49,
    SET_OFFSET_X_PLUS = 50,
    SET_OFFSET_Y_MINUS = 51,
    SET_OFFSET_Y_PLUS = 52,
    SET_OFFSET_RESET = 53,
    SET_UI_LANGUAGE = 54,
    SET_SHOW_TRACKER = 55,
    SET_TRACKER_CORNER = 56,
    SET_GAME_SYNC = 57,
    SET_MINIMAP_BLIPS = 58,
    SET_AUTO_SYNC = 59,
    SET_COLLECT_SOUND = 60,
    SET_UPDATE_CHECK = 61,
    SET_SETUP_GUIDE = 62,
    SET_KEY_0 = 170,  // one for each KeyAction
    SET_KEYS_RESET = 179,
    BTN_THEME_0 = 180,  // one for each icon style
    SET_ICON_STYLE = 63,
    SET_UI_SCALE = 64,  // size of the menu, card, tracker and messages
    SET_TELEPORT_KEY = 65,  // game pins: the teleport key on (G) or off
    SET_PIN_INFO = 66,
    SET_COLLECTED_DISPLAY = 67,
    SET_TARGET_MARKER = 68,
    BTN_RESET_POPUP = 69,
    BTN_PIN_MODE_0 = 190,   // game pins: one for each pin mode

    // Own filter presets (MapDataStore::kMaxPresets of each)
    BTN_USER_PRESET_ADD = 70,
    BTN_USER_PRESET_NAME = 71,
    BTN_USER_PRESET_OK = 72,
    BTN_USER_PRESET_CANCEL = 73,
    BTN_USER_PRESET_0 = 80,
    BTN_USER_PRESET_DEL_0 = 100,

    // Setup guide (setup_guide.h)
    BTN_SETUP_NEXT = 120,
    BTN_SETUP_BACK = 121,
    BTN_SETUP_CLOSE = 122,
    BTN_SETUP_NAME = 123,
    BTN_SETUP_CHOICE_0 = 130,
    BTN_SETUP_CHOICE_LAST = 159,

    BTN_OPEN_RELEASE_PAGE = 160,
};

struct ProjectedPin {
    MarkerRef ref{};
    float sx = 0.0f;
    float sy = 0.0f;
    bool collected = false;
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
    D2D1_RECT_F detailRect{};
    D2D1_RECT_F popupPreviewRect{};
    float popupPreviewMargin = 0.0f;
    D2D1_RECT_F trackerRect{};  // empty when the collection tracker is not drawn this frame
    std::vector<HitButton> buttons;

    // Projected pins cached each frame for instant hover picking
    std::vector<ProjectedPin> visiblePins;
    std::unordered_set<int64_t> liveGamePinIds;

    // Control Menu & Interaction State (pure Keyboard & Mouse)
    bool menuOpen = false;
    MenuTab activeTab = MenuTab::Filters;

    // Setup guide, shown instead of the menu (setup_guide.h)
    bool setupOpen = false;
    bool setupUpdatesOnly = false;
    bool setupKeepFilters = false;
    int setupStep = 0;
    int setupMarkers = 0;                  // SetupMarkers
    std::vector<bool> setupFiltersBefore;  // categories shown when the guide opened, both sources
    std::wstring setupFilterName;          // first preset made in the guide
    bool setupNaming = false;              // its name has the keyboard
    std::vector<std::pair<std::string, std::wstring>> setupLanguages;  // code, name

    bool unsupportedGame = false;  // another build of the game than the one the mod knows
    std::wstring newerVersion;  // "1.17", empty when this one is the latest or nobody asked

    // Live cursor position in overlay DIPs (tracked even when click-through!)
    float mouseX = 0.0f;
    float mouseY = 0.0f;

    // Marker selection: hovered on native map OR pinned from search/menu
    MarkerRef hoveredMarker{};
    MarkerRef pinnedMarker{};
    float detailScroll = 0.0f;

    // Sections of the settings: look, map, keys, game sync, advanced
    static constexpr int kSettingSections = 5;
    std::array<bool, kSettingSections> settingsOpen{true, true, false, false, false};

    // Menu list scroll
    float listScroll = 0.0f;
    float listMaxScroll = 0.0f;
    int listCursor = 0;
    std::vector<MenuListRow> menuRows;

    // Search state
    std::wstring searchW;
    bool searchFocused = false;
    bool searchDirty = false;
    std::vector<MarkerRef> searchResults;

    // Own filter presets: the name being typed, and the one whose deletion waits for a second click
    bool presetNaming = false;
    std::wstring presetName;
    int presetDeleteArmed = -1;

    // Choosing a key: the KeyAction that waits for one, or -1. The press that answers must do nothing else.
    int keyCapture = -1;
    double keyQuietUntil = 0.0;  // on animTime

    std::wstring actionLabel(KeyAction a) const { return Config::keyLabel(cfg.keyNameOf(a)); }
    // "Teleport Here (G)"
    std::wstring withKey(const wchar_t* text, KeyAction a) const {
        return cfg.key(a) == 0 ? std::wstring(text) : text + (L" (" + actionLabel(a) + L")");
    }

    bool typingText() const {
        return searchFocused || presetNaming || setupNaming || keyCapture >= 0 || animTime < keyQuietUntil;
    }
    void leavePresetEditing() {
        presetNaming = false;
        presetName.clear();
        presetDeleteArmed = -1;
        keyCapture = -1;
    }

    // The game's 100% checklist. A click on a line shows only its uncollected markers until the next
    // click on it; the player's filters wait meanwhile and are never written over.
    GameProgress gameProgress;
    int progressFocus = -1;
    std::vector<bool> progressFiltersBefore;  // both sources, by category

    // Transient toast feedback
    std::wstring toastText;
    double toastTimer = 0.0;
    double animTime = 0.0;

    // The marker the card, and the keys to tick it or go there, are about. With the menu open the pinned one
    // stays, so that the mouse can reach the card; closed, the pin under the mouse comes first (#7).
    MarkerRef activeDetailMarker() const {
        const bool hover = cfg.showDetailOnHover && hoveredMarker.valid();
        if (pinnedMarker.valid() && (menuOpen || !hover)) return pinnedMarker;
        return hover ? hoveredMarker : MarkerRef{};
    }

    MarkerRef waypointTarget;
    TargetMarkerScreen targetMarkerScreen;

    void markerWorldPos(const Marker& m, double& wx, double& wy) const {
        wx = m.wx + (m.positionOverridden ? 0.0 : cfg.offsetWx);
        wy = m.wy + (m.positionOverridden ? 0.0 : cfg.offsetWy);
    }

    void showToast(const std::wstring& msg, double seconds = 2.4) {
        toastText = msg;
        toastTimer = seconds;
    }

    void saveConfig() const {
        cfg.save(iniPath);
    }

    // The categories shown, kept for the next session (filters.txt)
    void saveFilters() const {
        if (progressFocus >= 0) return;  // what is shown now is not the player's choice
        if (!data.filtersPath.empty()) data.saveFilters(data.filtersPath);
    }

    bool hidingCollected() const { return cfg.hideCollected || progressFocus >= 0; }

    struct ProgressMarkers { int total = 0; int collected = 0; };
    ProgressMarkers progressMarkers(const ProgressLine& line) const {
        ProgressMarkers n;
        for (int id : line.categories) {
            const auto it = data.mapgenie.catIdToIndex.find(id);
            if (it == data.mapgenie.catIdToIndex.end()) continue;
            n.total += data.mapgenie.categories[it->second].totalCount;
            n.collected += data.mapgenie.categories[it->second].collectedCount;
        }
        return n;
    }

    // Categories of the lines of the 100% checklist, without the lines the game says are finished
    std::vector<bool> progressFilter() const {
        std::vector<bool> shown(data.mapgenie.categories.size(), false);
        const auto& lines = progressLines();
        for (size_t i = 0; i < lines.size(); ++i) {
            if (gameProgress.share[i] >= 99.999f) continue;
            for (int id : lines[i].categories) {
                const auto it = data.mapgenie.catIdToIndex.find(id);
                if (it != data.mapgenie.catIdToIndex.end()) shown[it->second] = true;
            }
        }
        return shown;
    }

    void applyProgressFilter() {
        const auto shown = progressFilter();
        data.gamersky.setAllCategories(false);
        for (size_t i = 0; i < shown.size(); ++i) data.mapgenie.categories[i].enabled = shown[i];
    }

    bool progressFilterShown() const {
        if (cfg.source == MapSource::Gamersky) return false;
        for (const auto& c : data.gamersky.categories) if (c.enabled) return false;
        const auto shown = progressFilter();
        for (size_t i = 0; i < shown.size(); ++i) if (data.mapgenie.categories[i].enabled != shown[i]) return false;
        return !shown.empty();
    }

    void endProgressFocus() {
        if (progressFocus < 0) return;
        progressFocus = -1;
        size_t i = 0;
        for (Dataset* ds : {&data.gamersky, &data.mapgenie}) {
            for (auto& c : ds->categories) {
                if (i < progressFiltersBefore.size()) c.enabled = progressFiltersBefore[i];
                ++i;
            }
        }
        progressFiltersBefore.clear();
    }

    // False when the line has no marker on the map as it is set.
    bool startProgressFocus(int lineIdx) {
        const auto& lines = progressLines();
        if (lineIdx < 0 || lineIdx >= static_cast<int>(lines.size()) || cfg.source == MapSource::Gamersky) return false;
        if (progressMarkers(lines[lineIdx]).total == 0) return false;
        endProgressFocus();
        for (Dataset* ds : {&data.gamersky, &data.mapgenie}) {
            for (auto& c : ds->categories) {
                progressFiltersBefore.push_back(c.enabled);
                c.enabled = false;
            }
        }
        for (int id : lines[lineIdx].categories) {
            const auto it = data.mapgenie.catIdToIndex.find(id);
            if (it != data.mapgenie.catIdToIndex.end()) data.mapgenie.categories[it->second].enabled = true;
        }
        progressFocus = lineIdx;
        return true;
    }

    bool savePresets() const {
        return data.presetsPath.empty() || data.savePresets(data.presetsPath);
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
        searchDirty = true;
        saveConfig();
    }

    void rebuildMenuRows(const PlayerTelemetry& tel) {
        menuRows.clear();
        if (cfg.gamePins) {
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
                gr.source = MapSource::MapGenie;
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
        } else if (activeTab == MenuTab::Filters) {
            auto appendDs = [&](const Dataset& ds) {
                if (!ds.loaded) return;
                for (int gi = 0; gi < static_cast<int>(ds.groups.size()); ++gi) {
                    MenuListRow gr;
                    gr.kind = MenuListRow::Kind::Group;
                    gr.source = ds.source;
                    gr.groupIdx = gi;
                    menuRows.push_back(gr);
                    if (ds.groups[gi].expanded) {
                        for (int ci : ds.groups[gi].categoryIndices) {
                            MenuListRow cr;
                            cr.kind = MenuListRow::Kind::Category;
                            cr.source = ds.source;
                            cr.groupIdx = gi;
                            cr.catIdx = ci;
                            menuRows.push_back(cr);
                        }
                    }
                }
            };
            if (cfg.source == MapSource::Gamersky || cfg.source == MapSource::Both) appendDs(data.gamersky);
            if (cfg.source == MapSource::MapGenie || cfg.source == MapSource::Both) appendDs(data.mapgenie);
        } else if (activeTab == MenuTab::Search) {
            if (searchDirty) {
                std::string q = MapDataStore::wideToUtf8(searchW);
                data.search(cfg.source, q, tel.wx, tel.wy, cfg.hideCollected, searchResults, 120, texts.locale());
                searchDirty = false;
            }
            for (const auto& ref : searchResults) {
                MenuListRow sr;
                sr.kind = MenuListRow::Kind::SearchResult;
                sr.source = ref.source;
                sr.markerRef = ref;
                menuRows.push_back(sr);
            }
        } else if (activeTab == MenuTab::Progress) {
            const auto& lines = progressLines();
            for (int g = 0; g < kProgressGroups; ++g) {
                MenuListRow head;
                head.kind = MenuListRow::Kind::ProgressGroup;
                head.progressIdx = g;
                menuRows.push_back(head);
                for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
                    if (lines[i].group != g) continue;
                    MenuListRow r;
                    r.kind = MenuListRow::Kind::ProgressItem;
                    r.progressIdx = i;
                    menuRows.push_back(r);
                }
            }
        } else {
            // Settings rows, by section; the icon style has its own buttons above the list
            const std::vector<int> sections[kSettingSections] = {
                {SET_UI_SCALE, SET_ICON_SCALE, SET_OVERLAY_OPACITY, SET_SHOW_BANNER, SET_UI_LANGUAGE},
                {SET_OVERLAY_ENABLED, SET_DETAIL_ON_HOVER, SET_HIDE_COLLECTED, SET_SHOW_TRACKER, SET_TRACKER_CORNER,
                 SET_MINIMAP_BLIPS, SET_SHOW_NEARBY_HUD},
                {SET_KEY_0 + static_cast<int>(KeyAction::Menu), SET_KEY_0 + static_cast<int>(KeyAction::Collect),
                 SET_KEY_0 + static_cast<int>(KeyAction::Teleport), SET_KEY_0 + static_cast<int>(KeyAction::Overlay),
                 SET_KEY_0 + static_cast<int>(KeyAction::Source), SET_KEYS_RESET},
                {SET_GAME_SYNC, SET_COLLECT_SOUND},
                {SET_AUTO_SYNC, SET_SYNC_DELAY_PLUS, SET_OFFSET_X_PLUS, SET_OFFSET_Y_PLUS, SET_OFFSET_RESET,
                 SET_UPDATE_CHECK, SET_SETUP_GUIDE},
            };
            for (int s = 0; s < kSettingSections; ++s) {
                MenuListRow head;
                head.kind = MenuListRow::Kind::Section;
                head.groupIdx = s;
                menuRows.push_back(head);
                if (!settingsOpen[s]) continue;
                for (int id : sections[s]) {
                    MenuListRow r;
                    r.kind = MenuListRow::Kind::SettingItem;
                    r.settingId = id;
                    menuRows.push_back(r);
                }
            }
        }

        if (menuRows.empty()) {
            listCursor = 0;
        } else {
            listCursor = std::clamp(listCursor, 0, static_cast<int>(menuRows.size()) - 1);
        }
    }
};

}  // namespace lmap
