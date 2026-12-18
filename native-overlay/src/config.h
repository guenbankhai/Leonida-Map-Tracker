#pragma once
#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <utility>
#include "coords.h"
#include "popup_position.h"

namespace lmap {

enum class MapSource : int {
    Gamersky = 0,  // 游民星空 中文
    MapGenie = 1,  // MapGenie EN
    Both     = 2,  // 双源合并
};


// What has a key of its own, chosen in the settings
enum class KeyAction : int { Menu, Overlay, Collect, Teleport, Source, Count };
constexpr int kKeyActions = static_cast<int>(KeyAction::Count);

enum class PinInfo { Simple, Full };
enum class CollectedDisplay { Hide, Dim };

struct Config {
    UINT menuKey          = 'N';     // Open/close Control Menu
    UINT overlayToggleKey = 'O';     // Show/hide markers on native game map
    UINT quickCollectKey  = 'C';     // Toggle collected on hovered marker (on native map)
    UINT quickTeleportKey = 'G';     // Teleport to hovered marker (on native map)
    UINT quickSourceKey   = VK_TAB;  // Next marker source (on native map)
    std::string menuKeyName          = "N";
    std::string overlayToggleKeyName = "O";
    std::string quickCollectKeyName  = "C";
    std::string quickTeleportKeyName = "G";
    std::string quickSourceKeyName   = "TAB";

    // Overlay display & motion-sync settings
    // Code of a data/lang/<code>.txt file ("en", "fr", "zh", "pt-BR"…); empty until chosen
    std::string uiLanguage;
    MapSource source       = MapSource::MapGenie;
    bool sourceInIni       = false;  // "source" read from the .ini: the language does not choose it
    bool overlayEnabled    = true;
    bool gamePins          = true;   // markers shown as the game's own blips instead of drawn icons
    static constexpr int kServicesPinMode = 0;
    static constexpr int kPinModes = 3;
    static const char* pinModeName(int mode);  // "services", "loot", "challenges": in the .ini
    int pinMode            = 1;      // game pins: the one mode shown (data/pin_modes.txt)
    PinInfo pinInfo        = PinInfo::Simple;
    PopupPosition popup;
    bool targetMarker = true;
    CollectedDisplay collectedDisplay = CollectedDisplay::Hide;  // game pins
    bool showDetailOnHover = true;
    bool hideCollected     = false;
    bool showNearbyHud     = false;
    bool showMapBanner     = true;
    bool showTracker       = true;
    bool gameSync          = true;   // tick markers the game itself reports as found
    int minimapBlips       = 0;      // game blips on the nearest uncollected markers (0 = off, max 40)
    int minimapBlipRange   = 300;    // metres around the player
    std::string minimapBlipStyle = "blip_style_pickup_object";
    int cursorProbe = 0;  // research: 1 marks the map centre and pan target on the map, 2 also logs map object changes (cursor_probe.txt)
    bool overlayCopy = false;  // picture copied to the window (as under Wine), to try that mode on Windows
    bool statProbe = false;  // research: read the statistics of data/stat_probe.txt once, results to stat_probe_results.txt
    bool minimapBlipCatalog = false;  // research: show the candidates of data/minimap_catalog.txt around the player once
    bool blipProbe = false;  // research: log the game's own blips after load and pause-map closes, results to blip_probe.txt
    float trackerX         = -1.0f;  // free position in DIPs after a mouse drag; negative = use trackerCorner
    float trackerY         = -1.0f;
    int trackerCorner      = 1;  // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    float iconScale        = 1.0f;
    float uiScale          = 1.0f;   // menu, card, tracker and messages; the pins keep iconScale alone
    static constexpr float kUiScales[] = {0.8f, 0.9f, 1.0f, 1.15f, 1.3f, 1.5f};
    static constexpr int kIconStyles = 3;
    static const char* iconStyleName(int style);  // "neon", "arcade", "stickers": in the .ini and icons/<name>_atlas.png
    int iconStyle          = 0;      // the mod's own icons: 0 neon, 1 arcade, 2 stickers
    float overlayOpacity   = 0.94f;
    float menuOpacity      = 0.94f;
    int syncDelayMs        = 40;     // Pipeline latency compensation in ms (-50..150, live-tunable via '[' / ']')
    bool collectSound      = true;   // sound when the game sync ticks a marker while playing
    bool autoSync          = false;  // delay worked out from the game's frame time instead of syncDelayMs
    int updateCheck        = -1;     // look for a newer version at each start: 1 yes, 0 no, -1 never asked
    bool setupDone         = true;   // false: new installation, the setup guide opens by itself
    bool trueKeysTold      = false;  // the keys shared with TrueKeys were named once
    double offsetWx        = 0.0;
    double offsetWy        = 0.0;

    Calibration cal;

    void parseKeys();
    bool load(const std::filesystem::path& iniPath);
    // After load: the Windows language when none is set, and Gamersky by default for Chinese
    void resolveLanguage(const std::filesystem::path& langDir);
    bool isChinese() const { return uiLanguage == "zh"; }
    // "english", "French", "cn"… -> "en", "fr", "zh"; any other code kept as written
    static std::string normalizeLanguage(const std::string& value);
    bool save(const std::filesystem::path& iniPath) const;
    bool unread = false;  // the file is there but could not be read: never written over with the defaults

    static UINT parseKeyName(const std::string& name, UINT fallback);
    // "N", "F9", "TAB"; "0xDE" for a key without a name of its own
    static std::string keyName(UINT vk);
    // As shown to the player: the 0x.. ones as printed on their keyboard
    static std::wstring keyLabel(const std::string& name);

    UINT key(KeyAction a) const;
    const std::string& keyNameOf(KeyAction a) const;
    void setKey(KeyAction a, UINT vk);
    void resetKeys();
};

// Absent: a new player. Damaged: what could be saved of it was, the damaged file is kept under another name.
// Locked: not read, so never written over before it could be.
enum class ProgressLoad { Absent, Read, Damaged, Locked };

struct ProgressStore {
    std::unordered_set<std::string> collected;

    bool isCollected(const std::string& key) const {
        return collected.find(key) != collected.end();
    }

    bool toggle(const std::string& key) {
        auto it = collected.find(key);
        if (it != collected.end()) {
            collected.erase(it);
            return false;
        }
        collected.insert(key);
        return true;
    }

    ProgressLoad load(const std::filesystem::path& jsonPath, DWORD waitMs = 3000);
    // False: not written, the file is as it was. The file it replaces is kept as "<name>.bak".
    bool save(const std::filesystem::path& jsonPath, int tries = 6);
    // True once after a save that first had to take in a file locked until then.
    bool takeMerged() { return std::exchange(m_merged, false); }

    static bool parse(const std::string& text, std::unordered_set<std::string>& out);
    // The whole keys still readable in a cut or damaged file
    static void salvage(const std::string& text, std::unordered_set<std::string>& out);

private:
    std::string text() const;
    bool m_locked = false;
    bool m_merged = false;
};

}  // namespace lmap
