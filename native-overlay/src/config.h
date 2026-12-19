#pragma once
#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <utility>
#include "popup_position.h"

namespace lmap {

class BackgroundWriter;

// What has a key of its own, chosen in the settings
enum class KeyAction : int { Menu, Collect, Teleport, Count };
constexpr int kKeyActions = static_cast<int>(KeyAction::Count);

enum class PinInfo { Simple, Full };
enum class CollectedDisplay { Hide, Dim };

struct Config {
    UINT menuKey          = 'N';     // Open/close Control Menu
    UINT quickCollectKey  = 'C';     // Toggle collected on hovered marker (on native map)
    UINT quickTeleportKey = 'G';     // Teleport to hovered marker (on native map)
    std::string menuKeyName          = "N";
    std::string quickCollectKeyName  = "C";
    std::string quickTeleportKeyName = "G";

    // Overlay display & motion-sync settings
    // Code of a data/lang/<code>.txt file ("en", "fr", "zh", "pt-BR"…); empty until chosen
    std::string uiLanguage;
    bool overlayEnabled    = true;
    static constexpr int kServicesPinMode = 0;
    static constexpr int kServicesPinMode = 0;
    static constexpr int kPinModes = 3;
    static constexpr bool usesStockBlipDupes(int mode) { return mode == kServicesPinMode; }
    static const char* pinModeName(int mode);  // "services", "loot", "challenges": in the .ini
    int pinMode            = 1;      // game pins: the one mode shown (data/pin_modes.txt)
    PinInfo pinInfo        = PinInfo::Simple;
    PopupPosition popup;
    bool targetMarker = true;
    CollectedDisplay collectedDisplay = CollectedDisplay::Hide;  // game pins
    bool gameSync          = true;   // tick markers the game itself reports as found
    std::string pinFallbackStyle = "blip_style_pickup_object";
    int cursorProbe = 0;  // research: 1 marks the map centre and pan target on the map, 2 also logs map object changes (cursor_probe.txt)
    bool overlayCopy = false;  // picture copied to the window (as under Wine), to try that mode on Windows
    bool statProbe = false;  // research: read the statistics of data/stat_probe.txt once, results to stat_probe_results.txt
    bool perfLog = false;
    bool focusProbe = false;  // research: sample pause-map focus to focus_probe.txt
    bool blipProbe = false;  // research: log the game's own blips after load and pause-map closes, results to blip_probe.txt
    float menuOpacity      = 0.94f;
    int syncDelayMs        = 40;     // Pipeline latency compensation in ms (-50..150, live-tunable via '[' / ']')
    bool collectSound      = true;   // sound when the game sync ticks a marker while playing
    bool autoSync          = false;  // delay worked out from the game's frame time instead of syncDelayMs
    double offsetWx        = 0.0;
    double offsetWy        = 0.0;

    void parseKeys();
    bool load(const std::filesystem::path& iniPath, BackgroundWriter* writer = nullptr);
    // After load: use the Windows language when none is set
    void resolveLanguage(const std::filesystem::path& langDir);
    // "english", "French", "cn"… -> "en", "fr", "zh"; any other code kept as written
    static std::string normalizeLanguage(const std::string& value);
    bool save(const std::filesystem::path& iniPath, BackgroundWriter* writer = nullptr) const;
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

    bool applyGameTick(const std::string& key, bool value);
    ProgressLoad load(const std::filesystem::path& jsonPath, DWORD waitMs = 3000,
                      BackgroundWriter* writer = nullptr, bool restore = true);
    // False: not written, the file is as it was. The file it replaces is kept as "<name>.bak".
    bool save(const std::filesystem::path& jsonPath, int tries = 6);
    bool mergeBeforeSave(const std::filesystem::path& jsonPath, BackgroundWriter* writer = nullptr);
    // True once after a save that first had to take in a file locked until then.
    bool takeMerged() { return std::exchange(m_merged, false); }

    static bool parse(const std::string& text, std::unordered_set<std::string>& out);
    // The whole keys still readable in a cut or damaged file
    static void salvage(const std::string& text, std::unordered_set<std::string>& out);

    std::string text() const;

private:
    std::unordered_set<std::string> m_diskExclusions;
    bool m_locked = false;
    bool m_merged = false;
};

}  // namespace lmap
