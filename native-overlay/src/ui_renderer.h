#pragma once
#include <array>
#include <d2d1_1.h>
#include <dwrite_1.h>
#include <string_view>
#include <wrl/client.h>
#include "app_state.h"
#include "tile_manager.h"

namespace lmap {

class UiRenderer {
public:
    bool init(ID2D1Factory1* d2dFactory, ID2D1DeviceContext* dc);
    void shutdown();

    void render(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                const PlayerTelemetry& tel, float viewW, float viewH, bool projectPins = true);

    // Alpha of the black the picture starts from (0: see-through)
    void setBackdrop(float alpha) { m_backdrop = alpha; }

    void projectGamePins(OverlayAppState& st);

private:
    void renderPinMenu(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons);
    void renderPinPopup(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                        const PlayerTelemetry& tel, bool preview);
    void drawPinText(ID2D1DeviceContext* dc, std::wstring_view text, const D2D1_RECT_F& rect,
                     IDWriteTextFormat* font, float tracking, D2D1_COLOR_F color,
                     DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING);
    void renderTargetMarker(ID2D1DeviceContext* dc, const OverlayAppState& st, IconAtlasManager& icons);
    void drawPinHighlight(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect);
    void drawPinSwitch(ID2D1DeviceContext* dc, float right, float mid, bool on);
    static D2D1_COLOR_F raw(uint32_t rgb, float a = 1.0f);
    float m_backdrop = 0.0f;

    Microsoft::WRL::ComPtr<ID2D1Factory1> m_d2dFactory;
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwrite;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_pinTitle, m_pinTab, m_pinRow, m_pinDetailTitle, m_pinBody;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> m_pinHighlight, m_pinRule;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_brush;

    std::vector<int> m_candidatesScratch;
};

}  // namespace lmap
