#pragma once
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <unordered_set>
#include "blip_probe.h"
#include "perf_log.h"

namespace lmap {

// Blip probe: memory that can be read now (committed, neither guard nor no-access). The last
// region found readable is kept, so the slots of one pool block cost one query.
struct ReadableCache {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
};

inline bool blipMemoryReadable(uintptr_t at, size_t size, ReadableCache& cache) {
    const uintptr_t end = at + size;
    if (at < 0x10000u || end < at || end > 0x7FFFFFFFFFFFull) return false;
    if (at >= cache.lo && end <= cache.hi) return true;
    uintptr_t cursor = at;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) return false;
        const uintptr_t regionLo = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t regionHi = regionLo + mbi.RegionSize;
        if (cursor == at && regionHi >= end) {
            cache.lo = regionLo;
            cache.hi = regionHi;
        }
        cursor = regionHi;
    }
    return true;
}

enum class PoolRead { Ok, NoPool, Layout, Fault };

inline const char* blipPoolError(PoolRead result) {
    return result == PoolRead::NoPool ? "no blip pool" :
           result == PoolRead::Layout ? "layout mismatch" : "fault while reading";
}

// Call inside an SEH scope. The header and flags can move while the map runs.
inline PoolRead captureBlipPoolHeader(uintptr_t poolGlobal, BlipPoolHeader* header, ReadableCache& cache) {
    if (!blipMemoryReadable(poolGlobal, sizeof(uintptr_t), cache)) return PoolRead::NoPool;
    const uintptr_t pool = *reinterpret_cast<const uintptr_t*>(poolGlobal);
    if (pool == 0 || !blipMemoryReadable(pool, 0x34u, cache)) return PoolRead::NoPool;
    std::memcpy(&header->entries, reinterpret_cast<const void*>(pool + 0x00u), sizeof(header->entries));
    std::memcpy(&header->stride, reinterpret_cast<const void*>(pool + 0x08u), sizeof(header->stride));
    std::memcpy(&header->count, reinterpret_cast<const void*>(pool + 0x0Cu), sizeof(header->count));
    std::memcpy(&header->flags, reinterpret_cast<const void*>(pool + 0x28u), sizeof(header->flags));
    std::memcpy(&header->mask, reinterpret_cast<const void*>(pool + 0x30u), sizeof(header->mask));
    if (!blipPoolLayoutOk(*header)) return PoolRead::Layout;
    return PoolRead::Ok;
}

inline PoolRead readBlipPoolHeader(uintptr_t global, BlipPoolHeader& header, ReadableCache& cache) {
    __try {
        return captureBlipPoolHeader(global, &header, cache);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return PoolRead::Fault;
    }
}

template <typename T>
bool readBlipValue(uintptr_t address, T& value, ReadableCache& cache) {
    if (!blipMemoryReadable(address, sizeof(T), cache)) return false;
    __try {
        std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

enum class BlipSlotRead { Live, Inactive, Unavailable };

inline BlipSlotRead readBlipSlot(const BlipPoolHeader& pool, uint32_t handle, ReadableCache& flagsCache,
                                 ReadableCache& recordsCache, uint8_t* snapshot = nullptr) {
    const uint32_t slot = handle >> 8u;
    if (!handle || slot >= pool.count) return BlipSlotRead::Inactive;
    const uintptr_t flagsAddress = pool.flags + slot * sizeof(uint32_t);
    const uintptr_t record = pool.entries + slot * pool.stride;
    uint32_t flags = 0;
    if (!readBlipValue(flagsAddress, flags, flagsCache)) return BlipSlotRead::Unavailable;
    if (!blipSlotUsed(flags, pool.mask)) return BlipSlotRead::Inactive;
    if (!blipMemoryReadable(record, pool.stride, recordsCache)) return BlipSlotRead::Unavailable;
    __try {
        const auto* bytes = reinterpret_cast<const uint8_t*>(record);
        if (snapshot) {
            std::memcpy(snapshot, bytes, pool.stride);
            bytes = snapshot;
        }
        uint32_t actual;
        std::memcpy(&actual, bytes + kBlipHandleOff, sizeof(actual));
        if (actual != handle ||
            !blipSlotAlive(slot, flags, pool.mask, actual, bytes[kBlipRemovedOff], bytes[kBlipPublishedOff])) {
            return BlipSlotRead::Inactive;
        }
        const bool stable = *reinterpret_cast<const volatile uint32_t*>(flagsAddress) == flags &&
                            *reinterpret_cast<const volatile uint32_t*>(record + kBlipHandleOff) == handle;
        return stable ? BlipSlotRead::Live : BlipSlotRead::Inactive;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return BlipSlotRead::Unavailable;
    }
}

// Inspect the location's getter address to distinguish fixed coordinates from
// entity-backed locations. Never call the getter or dereference an entity.
inline bool readFixedBlipPosition(uintptr_t location, uintptr_t gameBase, ProbeBlip& blip,
                                  ReadableCache& cache, ReadableCache& tableCache) {
    if (location == 0) return false;
    uintptr_t table = 0, getter = 0;
    if (!readBlipValue(location, table, cache) || table == 0 ||
        !readBlipValue(table + kBlipLocationGetterOff, getter, tableCache)) return false;
    if (getter != gameBase + kBlipFixedCoordsGetterRva) return true;
    std::array<float, 3> xyz{};
    if (!readBlipValue(location + kBlipLocationCoordsOff, xyz, cache) ||
        !std::all_of(xyz.begin(), xyz.end(), [](float v) { return std::isfinite(v); })) return false;
    blip.x = xyz[0];
    blip.y = xyz[1];
    blip.z = xyz[2];
    blip.positionRead = true;
    return true;
}

struct BlipPoolUsage {
    size_t used = 0;    // Includes allocated slots that are not published yet.
    size_t owned = 0;
    size_t nonModLive = 0;  // Stock and any other mods; the pool has no owner field.
};

// Read-only walk of the game's blip pool (kBlipPoolRva). No C++ object to unwind in here:
// a fault ends the walk under SEH instead of the game.
inline PoolRead readBlipPool(uintptr_t poolGlobal, BlipPoolHeader* header, ProbeBlip* out, size_t cap,
                      size_t* count, uint32_t* unreadable, uint32_t* cursor = nullptr,
                      uint32_t slots = kBlipPoolMaxCount, BlipPoolUsage* usage = nullptr,
                      const std::unordered_set<uint32_t>* owned = nullptr, const TickBudget* budget = nullptr,
                      size_t* omittedOwned = nullptr,
                      const std::unordered_set<uint32_t>* stockSprites = nullptr) {
    *count = 0;
    *unreadable = 0;
    __try {
        ReadableCache cache;
        BlipPoolHeader current{};
        const auto result = captureBlipPoolHeader(poolGlobal, &current, cache);
        if (result != PoolRead::Ok) return result;
        if (cursor && *cursor != 0 && (header->entries != current.entries || header->stride != current.stride ||
            header->count != current.count || header->flags != current.flags || header->mask != current.mask))
            return PoolRead::Layout;
        *header = current;
        ReadableCache recordsCache, spriteCache, locationCache, tableCache;
        if (!blipMemoryReadable(static_cast<uintptr_t>(header->flags), header->count * sizeof(uint32_t), cache)) {
            return PoolRead::Layout;
        }
        const auto* flags = reinterpret_cast<const volatile uint32_t*>(static_cast<uintptr_t>(header->flags));
        uint32_t i = cursor ? *cursor : 0;
        const auto end = std::min(header->count, i + slots);
        for (; i < end && *count < cap && (!budget || budget->available()); ++i) {
            const uint32_t slotFlags = flags[i];
            if (!blipSlotUsed(slotFlags, header->mask)) continue;
            if (usage) ++usage->used;
            const uintptr_t blip = static_cast<uintptr_t>(header->entries) + static_cast<uintptr_t>(i) * header->stride;
            if (!blipMemoryReadable(blip, header->stride, recordsCache)) {
                ++*unreadable;
                continue;
            }
            const auto* bytes = reinterpret_cast<const uint8_t*>(blip);
            uint32_t handle = 0;
            std::memcpy(&handle, bytes + kBlipHandleOff, sizeof(handle));
            if (!blipSlotAlive(i, slotFlags, header->mask, handle, bytes[kBlipRemovedOff],
                                     bytes[kBlipPublishedOff])) {
                continue;
            }
            const bool isOwned = owned && owned->contains(handle);
            if (usage) {
                if (isOwned) ++usage->owned;
                else ++usage->nonModLive;
            }
            if (!out) {
                ++*count;  // The overlay's pause-map probe only counts alive slots.
                continue;
            }
            if (isOwned) {
                if (omittedOwned) ++*omittedOwned;
                continue;
            }
            ProbeBlip b{};
            b.handle = handle;
            uintptr_t sprite = 0;
            std::memcpy(&sprite, bytes + kBlipSpriteOff, sizeof(sprite));
            const bool spriteRead = sprite == 0 || readBlipValue(sprite + 0x08u, b.sprite, spriteCache);
            if (spriteRead && stockSprites && !stockSprites->contains(b.sprite)) continue;
            std::memcpy(&b.style, bytes + kBlipStyleOff, sizeof(b.style));
            std::memcpy(&b.category, bytes + kBlipCategoryOff, sizeof(b.category));
            uintptr_t location = 0;
            std::memcpy(&location, bytes + kBlipLocationOff, sizeof(location));
            const bool positionReadable = spriteRead &&
                readFixedBlipPosition(location, poolGlobal - kBlipPoolRva, b, locationCache, tableCache);
            if (flags[i] != slotFlags ||
                *reinterpret_cast<const volatile uint32_t*>(blip + kBlipHandleOff) != handle) continue;
            if (!spriteRead || !positionReadable) {
                ++*unreadable;
                continue;
            }
            out[(*count)++] = b;
        }
        if (cursor) *cursor = i;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return PoolRead::Fault;
    }
    return PoolRead::Ok;
}

}  // namespace lmap
