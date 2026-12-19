#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <istream>
#include <sstream>
#include "config.h"
#include <unordered_map>
#include <vector>
#include "map_data.h"

namespace lmap {

// The game's own blips, read from its pool for duplicate filtering and the research probe.
// Layout of VISE 0.8.0 (core/src/game_ui.cpp, map_blip_handles_in_category) for build 1.0.2.1:
// the pool global holds a pointer to a header {entries u64, stride u32, count u32, .., flags u64 at
// +0x28, mask u32 at +0x30}; a slot lives when its flags carry the mask, bit 31 is clear, its handle
// at +0x140 is (index << 8) | (flags >> 24), +0x14A (removed) is 0 and bit 0 of +0x114 (published) is 1.
inline constexpr uint32_t kBlipPoolRva = 0x7BC6828u;
inline constexpr uint32_t kBlipStride = 0x150u;
inline constexpr uint32_t kBlipPoolMaxCount = 0x10000u;
inline constexpr size_t kBlipStyleOff = 0x88u;       // style hash (VISE map_blip_style_offset)
// 1.0.2.1 BLIP_ADD_FOR_COORDS initializes the location object, and
// GET_BLIP_COORDS calls its getter via CBlip+0xB0 and vtable+0x28.
inline constexpr size_t kBlipLocationOff = 0xB0u;
inline constexpr size_t kBlipLocationCoordsOff = 0x10u;
inline constexpr size_t kBlipLocationGetterOff = 0x28u;
inline constexpr uint32_t kBlipFixedCoordsGetterRva = 0x427C50u;  // loads XYZ from location+0x10
inline constexpr size_t kBlipCategoryOff = 0x110u;   // legend filter category
inline constexpr size_t kBlipPublishedOff = 0x114u;
inline constexpr size_t kBlipSpriteOff = 0x128u;     // sprite override object, u32 sprite hash at +0x08 (VISE re-deep notes)
inline constexpr size_t kBlipHandleOff = 0x140u;
inline constexpr size_t kBlipRemovedOff = 0x14Au;

struct BlipPoolHeader {
    uint64_t entries = 0;
    uint32_t stride = 0;
    uint32_t count = 0;
    uint64_t flags = 0;
    uint32_t mask = 0;
};

inline bool blipPoolLayoutOk(const BlipPoolHeader& h) {
    return h.entries != 0 && h.flags != 0 && h.stride == kBlipStride && h.count != 0 && h.count <= kBlipPoolMaxCount;
}

inline bool blipSlotUsed(uint32_t slotFlags, uint32_t mask) {
    return (mask & ~slotFlags) == 0u && (slotFlags >> 31u) == 0u;
}

inline bool blipSlotAlive(uint32_t index, uint32_t slotFlags, uint32_t mask, uint32_t handle, uint8_t removed,
                          uint8_t published) {
    return blipSlotUsed(slotFlags, mask) && handle == ((index << 8u) | (slotFlags >> 24u)) && removed == 0u &&
           (published & 1u) != 0u;
}

// One blip of the game as the probe read it
struct ProbeBlip {
    uint32_t handle = 0;
    uint32_t style = 0;
    uint32_t category = 0;
    uint32_t sprite = 0;  // 0: no sprite override (the style's own icon)
    float x = 0.0f, y = 0.0f, z = 0.0f;
    bool positionRead = false;
};

inline constexpr bool canScanStockBlips(int pinMode, bool mapOpen) {
    return Config::usesStockBlipDupes(pinMode) && !mapOpen;
}

using GameBlipTypes = std::unordered_map<uint32_t, int>;

inline GameBlipTypes loadGameBlipTypes(std::istream& input, const Dataset& ds) {
    GameBlipTypes types;
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        uint32_t sprite = 0;
        int category = 0;
        if (!(fields >> std::hex >> sprite >> std::dec >> category) || sprite == 0) continue;
        const auto cat = ds.catIdToIndex.find(category);
        if (cat == ds.catIdToIndex.end()) continue;
        const int mode = ds.categories[cat->second].pinMode;
        if (Config::usesStockBlipDupes(mode)) types.emplace(sprite, category);
    }
    return types;
}

struct ProbeMatch {
    int marker = -1;  // index into Dataset::markers, -1: none within the distance
    double dist = 0.0;
};

// The data's marker nearest to (wx, wy) within maxDist metres
inline ProbeMatch nearestMarker(const Dataset& ds, double wx, double wy, double maxDist, int categoryId = -1,
                                double offsetWx = 0.0, double offsetWy = 0.0) {
    ProbeMatch best;
    std::vector<int> inRange;
    ds.queryWorldRect(wx - maxDist - std::max(0.0, offsetWx), wy - maxDist - std::max(0.0, offsetWy),
                      wx + maxDist - std::min(0.0, offsetWx), wy + maxDist - std::min(0.0, offsetWy), inRange);
    for (int i : inRange) {
        const auto& m = ds.markers[static_cast<size_t>(i)];
        if (categoryId >= 0 && m.catId != categoryId) continue;
        const double pinX = m.wx + (m.positionOverridden ? 0.0 : offsetWx);
        const double pinY = m.wy + (m.positionOverridden ? 0.0 : offsetWy);
        const double d = std::hypot(pinX - wx, pinY - wy);
        if (d <= maxDist && (best.marker < 0 || d < best.dist)) {
            best.marker = i;
            best.dist = d;
        }
    }
    return best;
}

// Each game blip can hide only its nearest marker in the sprite's category.
inline const Marker* gameBlipDuplicate(const Dataset& ds, const ProbeBlip& blip,
                                      const std::unordered_map<uint32_t, int>& categoriesBySprite,
                                      double offsetWx = 0.0, double offsetWy = 0.0) {
    const auto category = categoriesBySprite.find(blip.sprite);
    if (category == categoriesBySprite.end() || blip.sprite == 0 ||
        !std::isfinite(blip.x) || !std::isfinite(blip.y) ||
        (blip.x == 0.0f && blip.y == 0.0f) || std::abs(blip.x) == 50000.0f || std::abs(blip.y) == 50000.0f) {
        return nullptr;
    }
    const ProbeMatch match = nearestMarker(ds, blip.x, blip.y, 15.0, category->second, offsetWx, offsetWy);
    return match.marker >= 0 ? &ds.markers[static_cast<size_t>(match.marker)] : nullptr;
}

}  // namespace lmap
