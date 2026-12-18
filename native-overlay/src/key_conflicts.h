#pragma once
#include <windows.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include "config.h"

namespace lmap {

// TrueKeys (github.com/FiveNine/truekeys) gives the game a keyboard layout of its own, and reads the keys
// beside this mod: one key then does two things. Its default keys, outside and on the map.
inline bool trueKeysUses(UINT vk, bool onMap) {
    if (vk == 0 || vk > 0xFF) return false;
    if (vk == VK_TAB || vk == VK_SPACE || vk == VK_PRIOR || vk == VK_NEXT || vk == VK_DELETE) return true;
    if (vk >= '1' && vk <= '9') return !onMap;
    constexpr std::string_view map = "ACDEMPQRSVWY", elsewhere = "ABCDEFGHMNPQRSTVWXYZ";
    return (onMap ? map : elsewhere).find(static_cast<char>(vk)) != std::string_view::npos;
}

// "N, C": this mod's keys that TrueKeys uses at the same moment, empty when there is none
inline std::string keysSharedWithTrueKeys(const Config& cfg) {
    const struct { UINT vk; const std::string& name; bool mapOnly; } keys[] = {
        {cfg.menuKey, cfg.menuKeyName, false},
        {cfg.overlayToggleKey, cfg.overlayToggleKeyName, false},
        {cfg.quickCollectKey, cfg.quickCollectKeyName, true},
        {cfg.quickTeleportKey, cfg.quickTeleportKeyName, true},
    };
    std::string out;
    for (const auto& key : keys) {
        if (!trueKeysUses(key.vk, true) && (key.mapOnly || !trueKeysUses(key.vk, false))) continue;
        if (!out.empty()) out += ", ";
        for (char c : key.name) out += (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c;
    }
    return out;
}

// TrueKeys keeps its settings beside the game's .exe
inline bool trueKeysIn(const std::vector<std::filesystem::path>& dirs) {
    for (const auto& dir : dirs) {
        std::error_code ec;
        if (!dir.empty() && std::filesystem::is_regular_file(dir / L"truekeys.ini", ec)) return true;
    }
    return false;
}

// Where the game may be: the program's folder, the current one, and those of the files on the command
// line (a port is a program of its own, started with the path of the game). Needs shell32.
std::vector<std::filesystem::path> possibleGameDirs();

}  // namespace lmap
