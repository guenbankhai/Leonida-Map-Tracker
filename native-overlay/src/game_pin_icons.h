#pragma once
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <tuple>
#include <vector>
#include "map_data.h"
#include "shared_state.h"

namespace lmap {

// Game pins: the MapGenie icon of each category of a pin mode, cut from icons/mapgenie_atlas.png at
// half size, one icon per distinct atlas cell. The game keeps 64 sprite names per session (VISE), so
// the modes share the slots: a slot takes the image of the shown mode.
constexpr size_t kPinIconSlots = 64;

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

// The icons of one pin mode, in the order of the data, at most kPinIconSlots; slots from 1
inline std::vector<SharedBridge::PinIcon> cutPinIcons(const Dataset& mapgenie, int mode, const RgbaImage& atlas) {
    std::vector<SharedBridge::PinIcon> icons;
    std::map<std::tuple<int, int, int, int>, size_t> byCell;
    for (const auto& c : mapgenie.categories) {
        if (c.pinMode != mode || !c.iconRect.valid()) continue;
        const auto cell = std::make_tuple(c.iconRect.x, c.iconRect.y, c.iconRect.w, c.iconRect.h);
        const auto it = byCell.find(cell);
        if (it != byCell.end()) {
            icons[it->second].catIds.push_back(c.id);
            continue;
        }
        if (icons.size() >= kPinIconSlots) continue;
        RgbaImage half = halveRgbaRect(atlas, c.iconRect);
        if (half.pixels.empty()) continue;
        SharedBridge::PinIcon icon;
        icon.slot = static_cast<int>(icons.size()) + 1;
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
