#pragma once
#include <array>
#include <d2d1_1.h>
#include <dwrite_1.h>
#include <string_view>
#include <wrl/client.h>
#include "app_state.h"
#include "pin_sprites.h"
#include "tile_manager.h"
#include "ui_theme.h"

namespace lmap {

class UiRenderer {
public:
    bool init(ID2D1Factory1* d2dFactory, ID2D1DeviceContext* dc);
    void shutdown();

    void render(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                const PlayerTelemetry& tel, float viewW, float viewH);

    // The last picture still has stand-ins for some pins: it must be drawn again even if nothing moves
    bool pictureUnfinished() const { return m_pinSprites.waiting(); }
    // Alpha of the black the picture starts from (0: see-through)
    void setBackdrop(float alpha) { m_backdrop = alpha; }

private:
    void renderNativeMapPins(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                             const PlayerTelemetry& tel);
    void renderNativeMapBanner(ID2D1DeviceContext* dc, OverlayAppState& st);
    float renderUserPresets(ID2D1DeviceContext* dc, OverlayAppState& st, float x0, float x1, float y);
    void renderControlMenu(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                           const PlayerTelemetry& tel);
    void renderPinMenu(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                       const PlayerTelemetry& tel);
    void renderPinPopup(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                        const PlayerTelemetry& tel, bool preview);
    void drawPinText(ID2D1DeviceContext* dc, std::wstring_view text, const D2D1_RECT_F& rect,
                     IDWriteTextFormat* font, float tracking, D2D1_COLOR_F color,
                     DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING);
    void renderTargetMarker(ID2D1DeviceContext* dc, const OverlayAppState& st, IconAtlasManager& icons);
    void drawPinHighlight(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect);
    void drawPinSwitch(ID2D1DeviceContext* dc, float right, float mid, bool on);
    void renderMenuList(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                        const PlayerTelemetry& tel, float top, float bottom);
    void renderSetup(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons);
    void renderDetailCard(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                          const PlayerTelemetry& tel);
    void renderNearbyHud(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                         const PlayerTelemetry& tel);
    void renderCollectTracker(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons);
    void renderToast(ID2D1DeviceContext* dc, const OverlayAppState& st);

    void renderMarkerIcon(ID2D1DeviceContext* dc, IconAtlasManager& icons, MapSource src,
                          const Category* cat, float x, float y, float radius,
                          bool collected, bool highlighted, float alpha = 1.0f);
    void drawPillButton(ID2D1DeviceContext* dc, OverlayAppState& st, int btnId,
                        const D2D1_RECT_F& r, const std::wstring& label,
                        bool active, bool hovered, uint32_t accentRgb = 0x38E8FF);

    // rgba: a colour of the interface, as the theme has it. raw: the colour itself (pins, families)
    D2D1_COLOR_F rgba(uint32_t rgb, float a = 1.0f) const { return raw(themed(m_look, rgb), a); }
    static D2D1_COLOR_F raw(uint32_t rgb, float a = 1.0f);

    void useLook(int iconStyle);
    D2D1_ROUNDED_RECT round(const D2D1_RECT_F& r, float radius) const;
    void drawGlow(ID2D1DeviceContext* dc, const D2D1_ROUNDED_RECT& r, uint32_t rgb, float strength = 1.0f);
    void drawBevel(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, uint32_t lightRgb, float alpha);
    // border: a colour of the interface, or a family's. marked: the border stands out in every theme
    void drawPanel(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float radius, float alpha, uint32_t border,
                   float fade = 1.0f, bool marked = false);
    void drawValue(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& text, bool on);
    void drawSection(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& text, bool open, bool hovered);
    void drawThemeButtons(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons, float x0, float x1, float y);

    UiLook m_look = UiLook::Neon;
    float m_backdrop = 0.0f;
    static constexpr int kFonts = 10;
    std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>*, kFonts> fontSlots();
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_lookFonts[kUiLooks][kFonts];

    Microsoft::WRL::ComPtr<ID2D1Factory1> m_d2dFactory;
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwrite;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontTitle;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontBody;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontBodyCenter;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSmall;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSmallCenter;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontDesc;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSetupTitle;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSetupText;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSetupChoice;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fontSetupButton;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_pinTitle, m_pinTab, m_pinRow, m_pinDetailTitle, m_pinBody;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> m_pinHighlight, m_pinRule;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_brush;

    // Scratch buffer for grid query results in renderNativeMapPins (reused per frame).
    std::vector<int> m_candidatesScratch;

    // Pre-rendered pins for the native map hot loop (point 2 of issue #3).
    // Menu, detail card and HUD icons keep the direct drawing: a handful
    // per frame, at arbitrary radii.
    PinSprites m_pinSprites;
};

}  // namespace lmap
