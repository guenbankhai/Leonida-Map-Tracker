#pragma once
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <utility>
#include <algorithm>
#include <array>
#include <bitset>
#include <vector>
#include "map_data.h"
#include "shared_state.h"

namespace lmap {

// VISE holds 64 names and up to 256 immutable sprite versions per process.
constexpr size_t kPinIconSlots = 64;
constexpr size_t kPinSpriteAddLimit = 256;

// Every atlas cell has one name for this session. Modes may share a name
// between different cells, since their pins and sprite holds never overlap.
inline void assignPinIconSlots(std::array<std::vector<SharedBridge::PinIcon>, Config::kPinModes>& modes) {
    std::map<std::array<int, 4>, std::vector<std::pair<size_t, SharedBridge::PinIcon*>>> cells;
    for (size_t mode = 0; mode < modes.size(); ++mode) {
        for (auto& icon : modes[mode]) cells[icon.cell].emplace_back(mode, &icon);
    }
    std::vector<decltype(cells)::mapped_type*> groups;
    for (auto& [cell, uses] : cells) groups.push_back(&uses);
    std::stable_sort(groups.begin(), groups.end(), [](const auto* a, const auto* b) {
        return a->size() > b->size();
    });
    std::array<std::bitset<kPinIconSlots>, Config::kPinModes> used;
    for (const auto* uses : groups) {
        std::bitset<kPinIconSlots> unavailable;
        for (const auto& use : *uses) unavailable |= used[use.first];
        size_t slot = 0;
        while (slot < kPinIconSlots && unavailable.test(slot)) ++slot;
        for (const auto& [mode, icon] : *uses) {
            icon->slot = slot;
            if (slot < kPinIconSlots) used[mode].set(slot);
        }
    }
}

class PinSpriteCache {
public:
    struct Registration {
        uint32_t hash = 0;
        uint32_t revision = 0;
    };

    template<class Add, class Restore, class LimitWarning>
    uint32_t acquire(const SharedBridge::PinIcon& icon, Add add, Restore restore, LimitWarning warn) {
        if (icon.slot >= kPinIconSlots) return 0;
        auto found = m_registered.find(icon.cell);
        if (m_active[icon.slot]) {
            return found != m_registered.end() && m_active[icon.slot] == found->second.revision
                ? found->second.hash : 0;
        }
        if (found == m_registered.end()) {
            if (m_adds >= kPinSpriteAddLimit) {
                if (!std::exchange(m_warned, true)) warn();
                return 0;
            }
            const auto result = add();
            if (!result.hash || !result.revision) return 0;
            ++m_adds;
            m_names.set(icon.slot);
            found = m_registered.emplace(icon.cell, result).first;
        } else if (!restore(found->second.revision, found->second.hash)) {
            return 0;
        }
        m_active[icon.slot] = found->second.revision;
        m_hashes[icon.slot] = found->second.hash;
        return found->second.hash;
    }

    template<class Release>
    void release(Release remove) {
        for (size_t slot = 0; slot < m_active.size(); ++slot) {
            if (m_active[slot] && remove(m_hashes[slot])) m_active[slot] = 0;
        }
    }

    size_t adds() const { return m_adds; }
    size_t names() const { return m_names.count(); }
    size_t active() const {
        return std::count_if(m_active.begin(), m_active.end(), [](uint32_t revision) { return revision != 0; });
    }

private:
    // The atlas is decoded once per session, so a cell identifies its image.
    std::map<std::array<int, 4>, Registration> m_registered;
    std::array<uint32_t, kPinIconSlots> m_active{};
    std::array<uint32_t, kPinIconSlots> m_hashes{};
    std::bitset<kPinIconSlots> m_names;
    size_t m_adds = 0;
    bool m_warned = false;
};

struct RgbaImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;  // straight alpha, rows top down
};

// On a thread where COM is ready
inline bool decodePngRgba(const std::filesystem::path& path, RgbaImage& out) {
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICFormatConverter> conv;
    UINT w = 0, h = 0;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)) ||
        FAILED(conv->GetSize(&w, &h)) || w == 0 || h == 0 || w > 16384 || h > 16384) {
        return false;
    }
    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.pixels.assign(static_cast<size_t>(w) * h * 4, 0);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.pixels.size()), out.pixels.data()));
}

// The rectangle of the atlas at half size, 2x2 texels averaged with premultiplied alpha
inline RgbaImage halveRgbaRect(const RgbaImage& atlas, const IconRect& r) {
    RgbaImage out;
    if (!r.valid() || r.x < 0 || r.y < 0 || r.x + r.w > atlas.width || r.y + r.h > atlas.height) return out;
    out.width = r.w / 2;
    out.height = r.h / 2;
    out.pixels.assign(static_cast<size_t>(out.width) * out.height * 4, 0);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            double sum[3] = {0.0, 0.0, 0.0};
            int alpha = 0;
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    const uint8_t* p = &atlas.pixels[(static_cast<size_t>(r.y + 2 * y + dy) * atlas.width + r.x + 2 * x + dx) * 4];
                    for (int c = 0; c < 3; ++c) sum[c] += static_cast<double>(p[c]) * p[3];
                    alpha += p[3];
                }
            }
            uint8_t* o = &out.pixels[(static_cast<size_t>(y) * out.width + x) * 4];
            if (alpha == 0) continue;
            for (int c = 0; c < 3; ++c) o[c] = static_cast<uint8_t>(std::lround(sum[c] / alpha));
            o[3] = static_cast<uint8_t>(std::lround(alpha / 4.0));
        }
    }
    return out;
}

// The icons of one pin mode, in the order of the data, at most kPinIconSlots
inline std::vector<SharedBridge::PinIcon> cutPinIcons(const Dataset& mapgenie, int mode, const RgbaImage& atlas) {
    std::vector<SharedBridge::PinIcon> icons;
    std::map<std::array<int, 4>, size_t> byCell;
    for (const auto& c : mapgenie.categories) {
        if (c.pinMode != mode || !c.iconRect.valid()) continue;
        const std::array cell{c.iconRect.x, c.iconRect.y, c.iconRect.w, c.iconRect.h};
        const auto it = byCell.find(cell);
        if (it != byCell.end()) {
            icons[it->second].catIds.push_back(c.id);
            continue;
        }
        if (icons.size() >= kPinIconSlots) continue;
        RgbaImage half = halveRgbaRect(atlas, c.iconRect);
        if (half.pixels.empty()) continue;
        SharedBridge::PinIcon icon;
        icon.cell = cell;
        icon.catIds.push_back(c.id);
        icon.width = half.width;
        icon.height = half.height;
        icon.rgba = std::move(half.pixels);
        byCell.emplace(cell, icons.size());
        icons.push_back(std::move(icon));
    }
    return icons;
}

}  // namespace lmap
