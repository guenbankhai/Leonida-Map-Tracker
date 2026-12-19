#include "config.h"
#include "background_writer.h"
#include "ui_strings.h"
#include "json_mini.h"
#include "safe_file.h"
#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace lmap {

namespace {
std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool parseBool(const std::string& v, bool def) {
    std::string l = toLower(trim(v));
    if (l == "1" || l == "true" || l == "yes" || l == "on") return true;
    if (l == "0" || l == "false" || l == "no" || l == "off") return false;
    return def;
}

float parsePopupFraction(const std::string& text, float fallback) {
    float value = fallback;
    const auto* end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end
        ? PopupPosition::fraction(value, fallback) : fallback;
}
}  // namespace

UINT Config::parseKeyName(const std::string& name, UINT fallback) {
    std::string u = trim(name);
    for (char& c : u) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (u.empty() || u == "NONE") return 0;
    if (u.size() == 1 && ((u[0] >= 'A' && u[0] <= 'Z') || (u[0] >= '0' && u[0] <= '9'))) {
        return static_cast<UINT>(u[0]);
    }
    if (u.size() >= 2 && u[0] == 'F') {
        int n = std::atoi(u.c_str() + 1);
        if (n >= 1 && n <= 12) return static_cast<UINT>(VK_F1 + n - 1);
    }
    if (u == "HOME") return VK_HOME;
    if (u == "END") return VK_END;
    if (u == "PGUP" || u == "PAGEUP") return VK_PRIOR;
    if (u == "PGDN" || u == "PAGEDOWN") return VK_NEXT;
    if (u == "TAB") return VK_TAB;
    if (u == "DELETE" || u == "DEL") return VK_DELETE;
    if (u.rfind("0X", 0) == 0) {
        return static_cast<UINT>(std::strtoul(u.c_str() + 2, nullptr, 16));
    }
    return fallback;
}

std::string Config::keyName(UINT vk) {
    if (vk == 0) return "none";
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F12) return "F" + std::to_string(vk - VK_F1 + 1);
    switch (vk) {
        case VK_HOME: return "HOME";
        case VK_END: return "END";
        case VK_PRIOR: return "PAGEUP";
        case VK_NEXT: return "PAGEDOWN";
        case VK_TAB: return "TAB";
        case VK_DELETE: return "DELETE";
        default: break;
    }
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02X", vk & 0xFF);
    return buf;
}

std::wstring Config::keyLabel(const std::string& name) {
    const UINT vk = parseKeyName(name, 0);
    if (vk == 0) return L"\x2013";
    if (name.size() > 2 && (name[1] == 'x' || name[1] == 'X')) {
        wchar_t text[32] = {};
        if (GetKeyNameTextW(static_cast<LONG>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16), text, 32) > 0) return text;
    }
    return std::wstring(name.begin(), name.end());
}

namespace {
struct KeySlot {
    UINT Config::*key;
    std::string Config::*name;
    const char* iniKey;
};
constexpr KeySlot kKeySlots[kKeyActions] = {
    {&Config::menuKey, &Config::menuKeyName, "menu_key"},
    {&Config::quickCollectKey, &Config::quickCollectKeyName, "quick_collect_key"},
    {&Config::quickTeleportKey, &Config::quickTeleportKeyName, "quick_teleport_key"},
};
const KeySlot& slotOf(KeyAction a) { return kKeySlots[static_cast<int>(a)]; }
}  // namespace

const char* Config::pinModeName(int mode) {
    static const char* const names[kPinModes] = {"services", "loot", "challenges"};
    return names[mode >= 0 && mode < kPinModes ? mode : 1];
}

UINT Config::key(KeyAction a) const { return this->*slotOf(a).key; }
const std::string& Config::keyNameOf(KeyAction a) const { return this->*slotOf(a).name; }

void Config::setKey(KeyAction a, UINT vk) {
    this->*slotOf(a).key = vk;
    this->*slotOf(a).name = keyName(vk);
}

void Config::resetKeys() {
    const Config fresh;
    for (const auto& s : kKeySlots) {
        this->*s.key = fresh.*s.key;
        this->*s.name = fresh.*s.name;
    }
}

void Config::parseKeys() {
    menuKey          = parseKeyName(menuKeyName, 'N');
    quickCollectKey  = parseKeyName(quickCollectKeyName, 'C');
    quickTeleportKey = parseKeyName(quickTeleportKeyName, 'G');
}

std::string Config::normalizeLanguage(const std::string& value) {
    std::string v = value;
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
    std::string l = v;
    std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (l == "en" || l == "english") return "en";
    if (l == "fr" || l == "french") return "fr";
    if (l == "ru" || l == "russian") return "ru";
    if (l == "zh" || l == "cn" || l == "chinese") return "zh";
    return v;
}

void Config::resolveLanguage(const std::filesystem::path& langDir) {
    if (uiLanguage.empty()) uiLanguage = chooseInitialLanguage(langDir);
}

bool Config::load(const std::filesystem::path& iniPath, BackgroundWriter* writer) {
    parseKeys();
    std::string content;
    const FileRead read = readWholeFile(iniPath, content, 2000);
    unread = read == FileRead::Locked;
    if (unread) return false;
    std::istringstream f(content);
    if (read == FileRead::Absent) {
        save(iniPath, writer);
        return false;
    }
    std::string line;
    while (std::getline(f, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string k = toLower(trim(t.substr(0, eq)));
        std::string v = trim(t.substr(eq + 1));

        bool isKey = false;
        for (const auto& s : kKeySlots) {
            if (k != s.iniKey) continue;
            this->*s.name = v;
            isKey = true;
        }
        if (isKey) continue;
        if (k == "ui_language" || k == "language") {
            uiLanguage = normalizeLanguage(v);
        } else if (k == "overlay_enabled") {
            overlayEnabled = parseBool(v, true);
        } else if (k == "pin_mode") {
            for (int m = 0; m < kPinModes; ++m) {
                if (toLower(trim(v)) == pinModeName(m)) pinMode = m;
            }
        } else if (k == "pin_info") {
            pinInfo = toLower(v) == "full" ? PinInfo::Full : PinInfo::Simple;
        } else if (k == "popup_x") {
            popup.x = parsePopupFraction(v, PopupPosition{}.x);
        } else if (k == "popup_y") {
            popup.y = parsePopupFraction(v, PopupPosition{}.y);
        } else if (k == "target_marker") {
            targetMarker = parseBool(v, true);
        } else if (k == "collected_display") {
            collectedDisplay = toLower(v) == "dim" ? CollectedDisplay::Dim : CollectedDisplay::Hide;
        } else if (k == "minimap_blip_style") {
            if (!v.empty()) pinFallbackStyle = v;
        } else if (k == "cursor_probe") {
            cursorProbe = std::clamp(std::atoi(v.c_str()), 0, 2);
        } else if (k == "overlay_copy") {
            overlayCopy = parseBool(v, false);
        } else if (k == "stat_probe") {
            statProbe = parseBool(v, false);
        } else if (k == "perf_log") {
            perfLog = parseBool(v, false);
        } else if (k == "focus_probe") {
            focusProbe = parseBool(v, false);
        } else if (k == "blip_probe") {
            blipProbe = parseBool(v, false);
        } else if (k == "game_sync") {
            gameSync = parseBool(v, true);
        } else if (k == "menu_opacity") {
            menuOpacity = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.4f, 1.0f);
        } else if (k == "sync_delay_ms") {
            syncDelayMs = std::clamp(std::atoi(v.c_str()), -50, 150);
        } else if (k == "collect_sound") {
            collectSound = parseBool(v, true);
        } else if (k == "auto_sync") {
            autoSync = parseBool(v, false);
        } else if (k == "offset_wx") {
            offsetWx = std::clamp(std::atof(v.c_str()), -500.0, 500.0);
        } else if (k == "offset_wy") {
            offsetWy = std::clamp(std::atof(v.c_str()), -500.0, 500.0);
        }
    }
    parseKeys();
    return true;
}

bool Config::save(const std::filesystem::path& iniPath, BackgroundWriter* writer) const {
    if (unread) return false;
    std::ostringstream f;

    f << "# BlipMap configuration (Native World Map Overlay - Keyboard & Mouse)\n";
    f << "# Hotkeys: A-Z, 0-9, F1-F12, Home, End, PageUp, PageDown, Tab, or none. Also chosen in the N menu settings\n";
    f << "# Show or hide map pins in the menu settings\n";
    f << "# Live motion-sync tuning on native map: '[' (-5ms) and ']' (+5ms)\n\n";
    f << "[keys]\n";
    for (const auto& s : kKeySlots) f << s.iniKey << "=" << this->*s.name << "\n";
    f << "\n";

    f << "[overlay]\n";
    f << "ui_language=" << (uiLanguage.empty() ? "en" : uiLanguage) << "\n";
    f << "overlay_enabled=" << (overlayEnabled ? 1 : 0) << "\n";
    f << "pin_mode=" << pinModeName(pinMode) << "\n";
    f << "pin_info=" << (pinInfo == PinInfo::Full ? "full" : "simple") << "\n";
    f << "popup_x=" << popup.x << "\n";
    f << "popup_y=" << popup.y << "\n";
    f << "target_marker=" << (targetMarker ? 1 : 0) << "\n";
    f << "collected_display=" << (collectedDisplay == CollectedDisplay::Dim ? "dim" : "hide") << "\n";
    f << "game_sync=" << (gameSync ? 1 : 0) << "\n";
    f << "minimap_blip_style=" << pinFallbackStyle << "\n";
    if (overlayCopy) f << "overlay_copy=1\n";
    if (statProbe) f << "stat_probe=1\n";
    if (focusProbe) f << "focus_probe=1\n";
    if (blipProbe) f << "blip_probe=1\n";
    f << "perf_log=" << (perfLog ? 1 : 0) << "\n";
    if (cursorProbe) f << "cursor_probe=" << cursorProbe << "\n";
    f << "menu_opacity=" << menuOpacity << "\n";
    f << "sync_delay_ms=" << syncDelayMs << "\n";
    f << "collect_sound=" << (collectSound ? 1 : 0) << "\n";
    f << "auto_sync=" << (autoSync ? 1 : 0) << "\n\n";

    f << "[calibration]\n";
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "offset_wx=%.2f\noffset_wy=%.2f\n",
                  offsetWx, offsetWy);
    f << buf;
    std::string content;
    for (const char c : f.str()) {
        if (c == '\n') content += '\r';
        content += c;
    }
    return writer ? writer->submit(iniPath, std::move(content)) : writeWholeFile(iniPath, content);
}

namespace {
bool readProgress(const std::string& text, std::unordered_set<std::string>& collected,
                  std::unordered_set<std::string>* gameTicks = nullptr) {
    Json root;
    if (!Json::parse(text, root)) return false;
    const auto* arr = root.get("collected");
    if (!arr || !arr->isArray()) return false;
    for (const auto& el : arr->arr) {
        if (el.isString()) collected.insert(el.str);
    }
    if (const auto* game = root.get("game_derived"); gameTicks && game && game->isArray()) {
        for (const auto& el : game->arr) {
            if (el.isString() && collected.contains(el.str)) gameTicks->insert(el.str);
        }
    }
    return true;
}
}  // namespace

bool ProgressStore::parse(const std::string& text, std::unordered_set<std::string>& out) {
    return readProgress(text, out);
}

void ProgressStore::salvage(const std::string& text, std::unordered_set<std::string>& out) {
    // Keys look like "mg:1091661": letters, a colon, digits, both quotes there
    for (size_t at = text.find('"'); at != std::string::npos; at = text.find('"', at + 1)) {
        size_t i = at + 1;
        const size_t letters = i;
        while (i < text.size() && text[i] >= 'a' && text[i] <= 'z') ++i;
        if (i == letters || i - letters > 4 || i >= text.size() || text[i] != ':') continue;
        const size_t digits = ++i;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
        if (i == digits || i - digits > 12 || i >= text.size() || text[i] != '"') continue;
        out.insert(text.substr(letters, i - letters));
    }
}

ProgressLoad ProgressStore::load(const std::filesystem::path& jsonPath, DWORD waitMs,
                                 BackgroundWriter* writer, bool restore) {
    collected.clear();
    m_gameTicks.clear();
    m_diskExclusions.clear();
    m_merged = false;
    std::string content, other;
    const FileRead read = readWholeFile(jsonPath, content, waitMs);
    const auto tmp = withSuffix(jsonPath, L".tmp"), bak = withSuffix(jsonPath, L".bak");
    m_locked = read == FileRead::Locked;
    if (m_locked) {  // the backup meanwhile, to have something to show
        if (readWholeFile(bak, other) == FileRead::Read) salvage(other, collected);
        return ProgressLoad::Locked;
    }
    if (read == FileRead::Read && readProgress(content, collected, &m_gameTicks)) {
        DeleteFileW(tmp.c_str());  // left by a save cut short: out of date now
        return ProgressLoad::Read;
    }

    if (read == FileRead::Absent) {
        // Stopped in the middle of a save, between the old file and the new one. Without its
        // temporary file it is a new installation, or a progress deleted on purpose.
        if (readWholeFile(tmp, other, waitMs) != FileRead::Read) return ProgressLoad::Absent;
        if (!readProgress(other, collected, &m_gameTicks)) {
            collected.clear();
            salvage(other, collected);
            if (readWholeFile(bak, other, waitMs) == FileRead::Read) salvage(other, collected);
        }
    } else {
        SYSTEMTIME t{};
        GetLocalTime(&t);
        wchar_t suffix[64];
        std::swprintf(suffix, 64, L".damaged-%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const auto damaged = withSuffix(jsonPath, suffix);
        if (writer) writer->submit(damaged, content);
        else CopyFileW(jsonPath.c_str(), damaged.c_str(), FALSE);
        collected.clear();
        salvage(content, collected);
        if (readWholeFile(bak, other, waitMs) == FileRead::Read) salvage(other, collected);
    }
    if (restore && !collected.empty()) {
        if (writer) writer->submit(jsonPath, text());
        else writeWholeFile(jsonPath, text());  // the .bak stays as it is
    }
    return ProgressLoad::Damaged;
}

std::string ProgressStore::text() const {
    std::string out = "{\"collected\":[";
    std::vector<std::string> keys(collected.begin(), collected.end());
    std::sort(keys.begin(), keys.end());
    const auto appendKeys = [&](bool gameOnly) {
        bool first = true;
        for (const auto& key : keys) {
            if (gameOnly && !m_gameTicks.contains(key)) continue;
            if (!first) out += ',';
            first = false;
            out += Json::escape(key);
        }
    };
    appendKeys(false);
    if (!m_gameTicks.empty()) {
        out += "],\"game_derived\":[";
        appendKeys(true);
    }
    return out + "]}";
}

bool ProgressStore::setTick(const std::string& key, bool value, bool gameDerived) {
    if (m_locked) {
        if (value) m_diskExclusions.erase(key);
        else m_diskExclusions.insert(key);
    }
    if (!value) {
        m_gameTicks.erase(key);
        return collected.erase(key) != 0;
    }
    const bool added = collected.insert(key).second;
    if (!gameDerived) m_gameTicks.erase(key);
    else if (added) m_gameTicks.insert(key);  // keep existing player and legacy ticks protected
    return added;
}

bool ProgressStore::removeGameTick(const std::string& key) {
    return isGameTick(key) && setTick(key, false);
}

bool ProgressStore::mergeBeforeSave(const std::filesystem::path& jsonPath, BackgroundWriter* writer) {
    if (m_locked) {  // what it holds was never read: taken in first
        ProgressStore disk;
        if (disk.load(jsonPath, 0, writer, !writer) == ProgressLoad::Locked) return false;
        m_locked = false;
        m_merged = true;
        for (const auto& key : m_diskExclusions) disk.setTick(key, false);
        m_diskExclusions.clear();
        // In a conflict, preserve the tick if either copy lacks game provenance.
        for (const auto& key : disk.collected) setTick(key, true, disk.isGameTick(key));
    }
    return true;
}

bool ProgressStore::save(const std::filesystem::path& jsonPath, int tries) {
    return mergeBeforeSave(jsonPath) && writeWholeFile(jsonPath, text(), true, tries);
}

}  // namespace lmap
