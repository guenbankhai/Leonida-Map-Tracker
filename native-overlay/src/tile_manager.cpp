#include "tile_manager.h"
#include "vicehook_dyn.h"

namespace lmap {

bool IconAtlasManager::init(const std::filesystem::path& baseDir, ID2D1DeviceContext* dc) {
    shutdown();
    if (!dc) return false;

    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&m_wic));
    if (FAILED(hr)) {
        vh::log("WIC factory creation failed: 0x%08X", static_cast<unsigned>(hr));
        return false;
    }

    m_mgAtlas = loadBitmapFromFile(dc, baseDir / "icons" / "mapgenie_atlas.png");
    return m_mgAtlas != nullptr;
}

void IconAtlasManager::shutdown() {
    m_mgAtlas.Reset();
    m_wic.Reset();
}

Microsoft::WRL::ComPtr<ID2D1Bitmap> IconAtlasManager::loadBitmapFromFile(
    ID2D1DeviceContext* dc, const std::filesystem::path& path) {
    if (!m_wic || !dc || !std::filesystem::exists(path)) return nullptr;
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(m_wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnLoad, &decoder))) {
        return nullptr;
    }
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return nullptr;
    Microsoft::WRL::ComPtr<IWICFormatConverter> conv;
    if (FAILED(m_wic->CreateFormatConverter(&conv))) return nullptr;
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp))) return nullptr;
    return bmp;
}

}  // namespace lmap
