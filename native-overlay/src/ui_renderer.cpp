#include "ui_renderer.h"
#include "game_pin_look.h"
#include "coords.h"
#include "popup_text.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace lmap {

namespace {
// The same atlas cell used by cutPinIcons for each game blip.
void drawMapGenieIcon(ID2D1DeviceContext* dc, IconAtlasManager& icons, const Category& cat,
                      float x, float y, float size, float opacity = 1.0f) {
    auto* atlas = icons.mapgenieAtlas();
    const auto& r = cat.iconRect;
    if (!atlas || !r.valid()) return;
    const auto src = D2D1::RectF(static_cast<float>(r.x), static_cast<float>(r.y),
                                static_cast<float>(r.x + r.w), static_cast<float>(r.y + r.h));
    const auto dst = D2D1::RectF(x, y, x + size, y + size);
    dc->DrawBitmap(atlas, dst, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
}

bool ptIn(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::wstring formatDist(double meters) {
    wchar_t buf[64];
    if (meters >= 1000.0) {
        std::swprintf(buf, 64, L"%.2f km", meters / 1000.0);
    } else {
        std::swprintf(buf, 64, L"%.0f m", meters);
    }
    return buf;
}

const wchar_t* tr(const OverlayAppState& st, const char* key) {
    return st.texts.text(key);
}

}  // namespace

D2D1_COLOR_F UiRenderer::raw(uint32_t rgb, float a) {
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        a
    );
}

bool UiRenderer::init(ID2D1Factory1* d2dFactory, ID2D1DeviceContext* dc) {
    shutdown();
    m_d2dFactory = d2dFactory;
    if (!d2dFactory || !dc) return false;

    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(m_dwrite.GetAddressOf()));
    if (FAILED(hr)) return false;

    const wchar_t* family = L"Segoe UI";
    float scale = 1.0f;
    DWRITE_FONT_WEIGHT bold = DWRITE_FONT_WEIGHT_BOLD;
    DWRITE_FONT_STRETCH stretch = DWRITE_FONT_STRETCH_NORMAL;
    auto mkFont = [&](float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                      DWRITE_PARAGRAPH_ALIGNMENT valign, bool wrap,
                      Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        m_dwrite->CreateTextFormat(family, nullptr, weight == DWRITE_FONT_WEIGHT_BOLD ? bold : weight,
                                   DWRITE_FONT_STYLE_NORMAL, stretch,
                                   size * scale, L"", &out);
        if (out) {
            out->SetTextAlignment(align);
            out->SetParagraphAlignment(valign);
            out->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            // "0/20…", never "0/20" for 0/202
            Microsoft::WRL::ComPtr<IDWriteInlineObject> dots;
            if (!wrap) m_dwrite->CreateEllipsisTrimmingSign(out.Get(), &dots);
            if (!wrap) out->SetTrimming(&trim, dots.Get());
        }
    };

    using namespace pin_look;
    // Windows equivalents of the kit's plain and condensed game faces.
    family = L"Arial";
    scale = 1.0f / 0.72f;  // convert cap height to em size
    mkFont(rowCap, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_pinRow);
    mkFont(bodyCap, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true, m_pinBody);
    if (m_pinBody) {
        m_pinBody->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, bodyPitch, bodyCap / 0.72f);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_WORD, 0, 0};
        Microsoft::WRL::ComPtr<IDWriteInlineObject> dots;
        m_dwrite->CreateEllipsisTrimmingSign(m_pinBody.Get(), &dots);
        m_pinBody->SetTrimming(&trim, dots.Get());
    }
    family = L"Bahnschrift";
    stretch = DWRITE_FONT_STRETCH_CONDENSED;
    mkFont(titleCap, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_pinTitle);
    mkFont(tabCap, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_pinTab);
    mkFont(detailTitleCap, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, m_pinDetailTitle);

    auto gradient = [&](const D2D1_GRADIENT_STOP (&stops)[2], ID2D1LinearGradientBrush** out) {
        Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> colors;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &colors))) {
            dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(), D2D1::Point2F(1.0f, 0.0f)),
                                          colors.Get(), out);
        }
    };
    const D2D1_GRADIENT_STOP highlight[] = {{0.0f, raw(text)}, {1.0f, raw(highlightEnd)}};
    const D2D1_GRADIENT_STOP rule[] = {{0.0f, raw(pink)}, {1.0f, raw(pink, 0.0f)}};
    gradient(highlight, m_pinHighlight.GetAddressOf());
    gradient(rule, m_pinRule.GetAddressOf());

    dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &m_brush);
    return (m_brush != nullptr);
}

void UiRenderer::shutdown() {
    m_brush.Reset();
    m_pinTitle.Reset();
    m_pinTab.Reset();
    m_pinRow.Reset();
    m_pinDetailTitle.Reset();
    m_pinBody.Reset();
    m_pinHighlight.Reset();
    m_pinRule.Reset();
    m_dwrite.Reset();
    m_d2dFactory.Reset();
}

void UiRenderer::render(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                        const PlayerTelemetry& tel, float viewW, float viewH, bool projectPins) {
    st.viewW = viewW;
    st.viewH = viewH;
    st.buttons.clear();
    st.popupPreviewRect = {};
    if (projectPins) {
        if (st.nativeMap.active && st.cfg.overlayEnabled && !tel.screenFadedOut) projectGamePins(st);
        else st.visiblePins.clear();
    }

    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    dc->Clear(D2D1::ColorF(0, 0, 0, m_backdrop));

    if (!tel.screenFadedOut) {
        if (st.nativeMap.active) {
            if (st.cfg.cursorProbe > 0) {
                // Research: cyan = map centre, magenta = map manager +0x430 (pan target)
                auto mark = [&](double wx, double wy, uint32_t rgb, float r) {
                    float sx = 0.0f, sy = 0.0f;
                    if (!st.nativeMap.projectWorldToDip(wx, wy, st.viewW, st.viewH, sx, sy)) return;
                    m_brush->SetColor(raw(rgb, 0.95f));
                    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(sx, sy), r, r), m_brush.Get(), 2.0f);
                    dc->DrawLine(D2D1::Point2F(sx - r - 6.0f, sy), D2D1::Point2F(sx + r + 6.0f, sy), m_brush.Get(), 1.5f);
                    dc->DrawLine(D2D1::Point2F(sx, sy - r - 6.0f), D2D1::Point2F(sx, sy + r + 6.0f), m_brush.Get(), 1.5f);
                };
                mark(st.nativeMap.camCenterX, st.nativeMap.camCenterY, 0x38E8FF, 10.0f);
                mark(st.nativeMap.targetX, st.nativeMap.targetY, 0xFF2BD6, 6.0f);
            }
        }
        if (!st.nativeMap.active && !st.menuOpen) {
            if (st.targetMarkerScreen.visible) renderTargetMarker(dc, st, icons);
            const float scale = st.viewH / pin_look::referenceHeight;
            for (const auto& treasure : st.treasureMarkerScreens) {
                const auto center = D2D1::Point2F(treasure.x * st.viewW, treasure.y * st.viewH);
                const auto ring = D2D1::Ellipse(center, 10.0f * scale, 10.0f * scale);
                m_brush->SetColor(raw(pin_look::panel, pin_look::panelAlpha));
                dc->FillEllipse(ring, m_brush.Get());
                m_brush->SetColor(raw(0xFFD36A));
                dc->DrawEllipse(ring, m_brush.Get(), scale);
                dc->FillEllipse(D2D1::Ellipse(center, 3.0f * scale, 3.0f * scale), m_brush.Get());
            }
        }

        if (st.cfg.pinInfo == PinInfo::Full && st.nativeMap.active && st.cfg.overlayEnabled && !st.menuOpen) {
            renderPinPopup(dc, st, icons, tel, false);
        }
    }

    if (st.menuOpen) {
        renderPinMenu(dc, st, icons);
        if (!st.settingsShown) renderPinPopup(dc, st, icons, tel, true);
    }
    dc->EndDraw();
}

void UiRenderer::projectGamePins(OverlayAppState& st) {
    st.visiblePins.clear();
    constexpr float hitRadius = 20.0f;
    // Retain candidates just beyond the view while the fallback hover can still reach them.
    constexpr float margin = kFallbackHoverRadius + kFallbackHoverRelease;
    if (st.visiblePins.capacity() < 512) st.visiblePins.reserve(512);

    // Candidate markers come from the dataset's world grid: only markers
    // inside the visible world rect (viewport + margin) are projected.
    // Include the stored coordinates of both exact pins and pins that still use the
    // user's calibration offsets. If projection cannot bound the view, scan every marker.
    double rectMinWx = 0.0, rectMinWy = 0.0, rectMaxWx = 0.0, rectMaxWy = 0.0;
    const bool haveRect = st.nativeMap.visibleWorldRect(st.viewW, st.viewH, margin,
                                                        rectMinWx, rectMinWy, rectMaxWx, rectMaxWy);
    if (haveRect) {
        rectMinWx -= std::max(0.0, st.cfg.offsetWx);
        rectMaxWx -= std::min(0.0, st.cfg.offsetWx);
        rectMinWy -= std::max(0.0, st.cfg.offsetWy);
        rectMaxWy -= std::min(0.0, st.cfg.offsetWy);
    }

    const auto& ds = st.data.mapgenie;
    if (!ds.loaded || st.liveGamePinIds.empty()) return;

    auto& candidates = m_candidatesScratch;
    if (haveRect) {
        ds.queryWorldRect(rectMinWx, rectMinWy, rectMaxWx, rectMaxWy, candidates);
    } else {
        candidates.clear();
        candidates.reserve(ds.markers.size());
        for (int i = 0; i < static_cast<int>(ds.markers.size()); ++i) candidates.push_back(i);
    }
    for (int i : candidates) {
        const auto& marker = ds.markers[i];
        if (!st.liveGamePinIds.contains(marker.id)) continue;
        double wx = 0.0, wy = 0.0;
        st.markerWorldPos(marker, wx, wy);
        float sx = 0.0f, sy = 0.0f;
        if (!st.nativeMap.projectWorldToDip(wx, wy, st.viewW, st.viewH, sx, sy)) continue;
        if (sx < -margin || sx > st.viewW + margin || sy < -margin || sy > st.viewH + margin) continue;
        st.visiblePins.push_back({{i}, sx, sy, hitRadius});
    }
}

void UiRenderer::drawPinText(ID2D1DeviceContext* dc, std::wstring_view label, const D2D1_RECT_F& rect,
                             IDWriteTextFormat* font, float tracking, D2D1_COLOR_F color,
                             DWRITE_TEXT_ALIGNMENT alignment) {
    if (!font || label.empty() || rect.right <= rect.left || rect.bottom <= rect.top) return;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(m_dwrite->CreateTextLayout(label.data(), static_cast<UINT32>(label.size()), font,
                                         rect.right - rect.left, rect.bottom - rect.top, &layout))) return;
    layout->SetTextAlignment(alignment);
    if (tracking != 0.0f) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout1> spaced;
        if (SUCCEEDED(layout.As(&spaced))) {
            spaced->SetCharacterSpacing(0.0f, tracking, 0.0f, {0, static_cast<UINT32>(label.size())});
        }
    }
    m_brush->SetColor(color);
    dc->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void UiRenderer::renderTargetMarker(ID2D1DeviceContext* dc, const OverlayAppState& st, IconAtlasManager& icons) {
    using namespace pin_look;
    const auto* category = st.data.getCategory(st.waypointTarget);
    if (!category) return;

    const float scale = st.viewH / referenceHeight;
    const auto& marker = st.targetMarkerScreen;
    const float x = marker.x * st.viewW, y = marker.y * st.viewH;
    const float radius = (iconSize / 2.0f + 4.0f) * scale;
    const float size = iconSize * scale;
    m_brush->SetColor(raw(panel, panelAlpha));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius, radius), m_brush.Get());
    m_brush->SetColor(raw(pink));
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius, radius), m_brush.Get(), scale);
    drawMapGenieIcon(dc, icons, *category, x - size / 2.0f, y - size / 2.0f, size);

    dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
    constexpr float labelWidth = 78.0f, labelHeight = 25.0f, gap = 5.0f;
    const float top = (y + radius) / scale + gap;
    const float fitTop = top + labelHeight <= st.viewH / scale ? top : (y - radius) / scale - gap - labelHeight;
    const float left = std::clamp(x / scale - labelWidth / 2.0f, 0.0f, std::max(0.0f, st.viewW / scale - labelWidth));
    const auto label = D2D1::RectF(left, fitTop, left + labelWidth, fitTop + labelHeight);
    m_brush->SetColor(raw(panel, panelAlpha));
    dc->FillRectangle(label, m_brush.Get());
    drawPinText(dc, std::to_wstring(std::lround(marker.distance)) + L" m", label,
                m_pinRow.Get(), rowTracking, raw(text), DWRITE_TEXT_ALIGNMENT_CENTER);
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void UiRenderer::drawPinHighlight(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect) {
    using namespace pin_look;
    m_brush->SetColor(raw(text));
    const float split = rect.left + (rect.right - rect.left) * highlightSolid;
    dc->FillRectangle(D2D1::RectF(rect.left, rect.top, m_pinHighlight ? split : rect.right, rect.bottom), m_brush.Get());
    if (m_pinHighlight) {
        m_pinHighlight->SetStartPoint(D2D1::Point2F(split, rect.top));
        m_pinHighlight->SetEndPoint(D2D1::Point2F(rect.right, rect.top));
        dc->FillRectangle(D2D1::RectF(split, rect.top, rect.right, rect.bottom), m_pinHighlight.Get());
    }
}

void UiRenderer::drawPinSwitch(ID2D1DeviceContext* dc, float right, float mid, bool on) {
    using namespace pin_look;
    const float left = right - switchWidth, top = mid - switchHeight / 2.0f;
    const float bottom = mid + switchHeight / 2.0f, radius = switchHeight / 2.0f;
    m_brush->SetColor(raw(switchEdge));
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left, top, right, bottom), radius, radius), m_brush.Get());
    m_brush->SetColor(on ? raw(pink) : raw(0xFFFFFF, switchOffAlpha));
    const auto innerBounds = D2D1::RectF(left + switchInset, top + switchInset, right - switchInset, bottom - switchInset);
    const float innerRadius = radius - switchInset;
    const auto inner = D2D1::RoundedRect(innerBounds, innerRadius, innerRadius);
    if (on) dc->FillRoundedRectangle(inner, m_brush.Get());
    else dc->DrawRoundedRectangle(inner, m_brush.Get(), switchInset);
    const auto centre = D2D1::Point2F(on ? right - knobOnOffset : left + knobOffOffset, mid);
    m_brush->SetColor(raw(switchEdge));
    dc->FillEllipse(D2D1::Ellipse(centre, knobSize / 2.0f + 1.0f, knobSize / 2.0f + 1.0f), m_brush.Get());
    m_brush->SetColor(raw(text));
    dc->FillEllipse(D2D1::Ellipse(centre, knobSize / 2.0f, knobSize / 2.0f), m_brush.Get());
}

void UiRenderer::renderPinMenu(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons) {
    using namespace pin_look;
    const float s = std::min(st.viewH / referenceHeight, st.viewW / panelWidth);
    if (s <= 0.0f) return;
    const float mx = st.mouseX / s, my = st.mouseY / s;
    auto toDip = [s](const D2D1_RECT_F& r) { return D2D1::RectF(r.left * s, r.top * s, r.right * s, r.bottom * s); };
    dc->SetTransform(D2D1::Matrix3x2F::Scale(s, s));
    const auto panelRect = D2D1::RectF(0.0f, 0.0f, panelWidth, st.viewH / s);
    st.menuRect = toDip(panelRect);
    m_brush->SetColor(raw(panel, panelAlpha * st.cfg.menuOpacity));
    dc->FillRectangle(panelRect, m_brush.Get());

    const float right = panelWidth - inset;
    drawPinText(dc, tr(st, "pins.title"), D2D1::RectF(inset, titleTop - 7.0f, right - 110.0f, tabTop),
                m_pinTitle.Get(), titleTracking, raw(text));
    auto tab = [&](int id, const D2D1_RECT_F& r, std::wstring_view label, bool active = false) {
        st.buttons.push_back({id, toDip(r)});
        const bool hovered = ptIn(r, mx, my);
        m_brush->SetColor(raw(0xFFFFFF, tabFillAlpha));
        dc->FillRectangle(r, m_brush.Get());
        m_brush->SetColor(raw(0xFFFFFF, tabEdgeAlpha));
        dc->DrawRectangle(r, m_brush.Get());
        if (hovered) drawPinHighlight(dc, r);
        if (active) {
            m_brush->SetColor(raw(pink));
            dc->FillRectangle(D2D1::RectF(r.left, r.bottom - ruleHeight, r.right, r.bottom), m_brush.Get());
        }
        drawPinText(dc, label, r, m_pinTab.Get(), tabTracking, raw(hovered ? panel : text), DWRITE_TEXT_ALIGNMENT_CENTER);
    };
    constexpr float closeWidth = 34.0f, languageWidth = 54.0f;
    const float headerBottom = titleTop + tabHeight;
    tab(BTN_LANG_TOGGLE, D2D1::RectF(right - closeWidth - tabGap - languageWidth, titleTop,
                                   right - closeWidth - tabGap, headerBottom), languageShortLabel(st.texts));
    tab(BTN_CLOSE_MENU, D2D1::RectF(right - closeWidth, titleTop, right, headerBottom), L"\u00D7");

    const char* modeKeys[] = {"pins.mode.services", "pins.mode.loot", "pins.mode.challenges"};
    const float modeWidth = (right - inset - 2.0f * tabGap) / Config::kPinModes;
    for (int mode = 0; mode < Config::kPinModes; ++mode) {
        const float x = inset + mode * (modeWidth + tabGap);
        tab(BTN_PIN_MODE_0 + mode, D2D1::RectF(x, tabTop, x + modeWidth, tabTop + tabHeight),
            tr(st, modeKeys[mode]), st.cfg.pinMode == mode);
    }
    const float resetTop = tabTop + tabHeight + tabGap * 2.0f;
    const float split = (inset + right) / 2.0f;
    tab(BTN_SETTINGS, D2D1::RectF(inset, resetTop, split - tabGap / 2.0f, resetTop + tabHeight),
        tr(st, "ui.settings"), st.settingsShown);
    tab(BTN_RESET_POPUP, D2D1::RectF(split + tabGap / 2.0f, resetTop, right, resetTop + tabHeight),
        tr(st, "pins.popup.reset"));

    st.rebuildMenuRows();
    const auto list = D2D1::RectF(inset, listTop, right, listBottom);
    st.listRect = toDip(list);
    st.listRowHeight = rowPitch * s;
    constexpr float groupValueWidth = 76.0f;
    const float valueRight = right - rowInset;
    st.groupToggleLeft = (valueRight - groupValueWidth) * s;
    const float listHeight = list.bottom - list.top;
    const float totalHeight = static_cast<float>(st.menuRows.size()) * rowPitch;
    st.listMaxScroll = std::max(0.0f, totalHeight - listHeight) * s;
    st.listScroll = std::clamp(st.listScroll, 0.0f, st.listMaxScroll);
    const float scroll = st.listScroll / s;
    dc->PushAxisAlignedClip(list, D2D1_ANTIALIAS_MODE_ALIASED);

    const int first = static_cast<int>(scroll / rowPitch);
    const int end = std::min(static_cast<int>(st.menuRows.size()), static_cast<int>((scroll + listHeight) / rowPitch) + 1);
    const auto& ds = st.data.mapgenie;
    for (int i = first; i < end; ++i) {
        const auto& row = st.menuRows[i];
        const float y = list.top + i * rowPitch - scroll;
        const float mid = y + highlightHeight / 2.0f;
        const auto r = D2D1::RectF(list.left, y, list.right, y + highlightHeight);
        const bool hovered = ptIn(r, mx, my) && ptIn(list, mx, my);
        const bool pinStatus = st.settingsShown && row.settingId == SET_OVERLAY_ENABLED;
        if (hovered && !pinStatus) drawPinHighlight(dc, r);
        m_brush->SetColor(raw(0xFFFFFF, dividerAlpha));
        dc->FillRectangle(D2D1::RectF(r.left, r.bottom, r.right, r.bottom + lineHeight), m_brush.Get());
        const auto ink = raw(hovered ? panel : text);
        auto label = [&](std::wstring_view word, float x, float endX, D2D1_COLOR_F color,
                         DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING) {
            drawPinText(dc, word, D2D1::RectF(x, r.top, endX, r.bottom), m_pinRow.Get(), rowTracking, color, alignment);
        };
        const float labelX = r.left + rowInset;
        if (row.kind == MenuListRow::Kind::Group) {
            const auto& group = ds.groups[row.groupIdx];
            const Category* representative = nullptr;
            int enabled = 0, total = 0;
            for (int ci : group.categoryIndices) {
                const auto& cat = ds.categories[ci];
                if (cat.pinMode != st.cfg.pinMode) continue;
                if (!representative) representative = &cat;
                ++total;
                if (cat.enabled) ++enabled;
            }
            label(group.expanded ? L"\u2304" : L"\u203A", labelX, labelX + 17.0f, ink);
            if (representative) drawMapGenieIcon(dc, icons, *representative, labelX + 20.0f, mid - iconSize / 2.0f, iconSize);
            label(group.displayName(), labelX + 54.0f, valueRight - groupValueWidth - 8.0f, ink);
            const auto toggle = D2D1::RectF(valueRight - groupValueWidth, mid - tabHeight / 2.0f,
                                           valueRight, mid + tabHeight / 2.0f);
            m_brush->SetColor(raw(hovered ? panel : (enabled ? pink : text), hovered ? 0.5f : (enabled ? 0.8f : tabEdgeAlpha)));
            dc->DrawRectangle(toggle, m_brush.Get());
            label(std::to_wstring(enabled) + L"/" + std::to_wstring(total), toggle.left, toggle.right, ink, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else if (row.kind == MenuListRow::Kind::Category) {
            const auto& cat = ds.categories[row.catIdx];
            const float boxX = labelX + 20.0f, boxY = mid - checkboxSize / 2.0f;
            const auto box = D2D1::RectF(boxX, boxY, boxX + checkboxSize, boxY + checkboxSize);
            m_brush->SetColor(cat.enabled ? raw(pink) : ink);
            if (cat.enabled) {
                dc->FillRectangle(box, m_brush.Get());
                m_brush->SetColor(raw(panel));
                dc->DrawLine(D2D1::Point2F(boxX + 5.0f, mid), D2D1::Point2F(boxX + 10.0f, mid + 5.0f), m_brush.Get(), 2.0f);
                dc->DrawLine(D2D1::Point2F(boxX + 10.0f, mid + 5.0f), D2D1::Point2F(boxX + 19.0f, mid - 5.0f), m_brush.Get(), 2.0f);
            } else {
                dc->DrawRectangle(box, m_brush.Get());
            }
            const float iconX = box.right + 8.0f;
            drawMapGenieIcon(dc, icons, cat, iconX, mid - iconSize / 2.0f, iconSize, cat.enabled ? 1.0f : 0.65f);
            label(cat.displayName(), iconX + iconSize + 10.0f, valueRight - 84.0f, cat.enabled || hovered ? ink : raw(muted));
            label(std::to_wstring(cat.collectedCount) + L"/" + std::to_wstring(cat.totalCount),
                  valueRight - 80.0f, valueRight, ink, DWRITE_TEXT_ALIGNMENT_TRAILING);
        } else if (st.settingsShown) {
            const int id = row.settingId;
            const char* key = nullptr;
            if (id >= SET_KEY_0 && id < SET_KEY_0 + kKeyActions) {
                constexpr const char* keyLabels[kKeyActions] = {
                    "ui.key_menu", "ui.key_collect", "ui.key_teleport"
                };
                const int action = id - SET_KEY_0;
                const auto binding = static_cast<KeyAction>(action);
                const bool capturing = st.keyCapture == action;
                const std::wstring value = capturing ? tr(st, "ui.key_wait")
                    : st.cfg.key(binding) != 0 ? st.actionLabel(binding) : tr(st, "ui.off");
                label(tr(st, keyLabels[action]), labelX, valueRight - 100.0f, ink);
                label(value, valueRight - 100.0f, valueRight, ink, DWRITE_TEXT_ALIGNMENT_TRAILING);
                continue;
            }
            if (pinStatus) {
                const auto [enabled, total] = ds.countPinCategories(st.cfg.pinMode);
                const bool on = st.cfg.overlayEnabled;
                const auto color = raw(!on || enabled == 0 ? warning : text);
                const float captionRight = valueRight - switchWidth - switchGap;
                const std::wstring details = std::wstring(tr(st, modeKeys[st.cfg.pinMode])) + L" \u00B7 " +
                    std::to_wstring(enabled) + L"/" + std::to_wstring(total) + L" " + tr(st, "pins.categories");
                drawPinText(dc, tr(st, on ? "pins.status.on" : "pins.status.off"),
                            D2D1::RectF(labelX, r.top + 3, captionRight, mid + 3),
                            m_pinRow.Get(), rowTracking, color);
                drawPinText(dc, details, D2D1::RectF(labelX, mid - 3, captionRight, r.bottom - 3),
                            m_pinRow.Get(), rowTracking, color);
                drawPinSwitch(dc, valueRight, mid, on);
                continue;
            }
            bool on = false;
            switch (id) {
                case SET_GAME_SYNC: key = "ui.sync_collected_items_from_game"; on = st.cfg.gameSync; break;
                case SET_COLLECT_SOUND: key = "ui.collect_sound"; on = st.cfg.collectSound; break;
                case SET_AUTO_SYNC: key = "ui.auto_sync_delay"; on = st.cfg.autoSync; break;
            }
            if (key) {
                label(tr(st, key), labelX, valueRight - switchWidth - switchGap, ink);
                drawPinSwitch(dc, valueRight, mid, on);
                continue;
            }
            if (id == SET_RESYNC) {
                const char* caption = "ui.resync";
                switch (st.resyncStatus) {
                    case ResyncStatus::Pending: caption = st.nativeMap.active ? "ui.resync_pending" : "ui.resync_running"; break;
                    case ResyncStatus::Running: caption = "ui.resync_running"; break;
                    case ResyncStatus::Done: caption = "ui.resync_done"; break;
                    case ResyncStatus::Idle: break;
                }
                label(tr(st, caption), labelX, valueRight, ink);
                continue;
            }
            if (id == SET_PROGRESS_RESET) {
                label(tr(st, "ui.progress_reset"), labelX, valueRight, ink);
                continue;
            }
            if (id == SET_KEYS_RESET || id == SET_OFFSET_RESET) {
                label(tr(st, id == SET_KEYS_RESET ? "ui.keys_reset" : "ui.reset_offset_sync_delay"), labelX, valueRight, ink);
                continue;
            }
            const bool delay = id == SET_SYNC_DELAY_PLUS;
            const bool xOffset = id == SET_OFFSET_X_PLUS;
            const int minus = delay ? SET_SYNC_DELAY_MINUS : xOffset ? SET_OFFSET_X_MINUS : SET_OFFSET_Y_MINUS;
            const int amount = delay ? st.syncDelayMs() : static_cast<int>(xOffset ? st.cfg.offsetWx : st.cfg.offsetWy);
            const float stepWidth = 32.0f;
            const float valueLeft = valueRight - 138.0f;
            const float buttonTop = mid - tabHeight / 2.0f;
            const float buttonBottom = buttonTop + tabHeight;
            const auto minusRect = D2D1::RectF(valueLeft, buttonTop, valueLeft + stepWidth, buttonBottom);
            const auto plusRect = D2D1::RectF(valueRight - stepWidth, buttonTop, valueRight, buttonBottom);
            // Click targets must also stay within the scrolled list.
            const auto step = [&](int button, D2D1_RECT_F bounds, std::wstring_view caption) {
                bounds.top = std::max(bounds.top, list.top);
                bounds.bottom = std::min(bounds.bottom, list.bottom);
                if (bounds.bottom > bounds.top) tab(button, bounds, caption);
            };
            step(minus, minusRect, L"−");
            step(id, plusRect, L"+");
            label(tr(st, delay ? "ui.motion_sync_delay" : xOffset ? "ui.world_x_offset_10m" : "ui.world_y_offset_10m"),
                  labelX, valueLeft - 8.0f, ink);
            label(std::to_wstring(amount) + (delay ? L" ms" : L" m"), minusRect.right, plusRect.left, ink,
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            const char* key = "pins.collected_display";
            bool on = st.cfg.collectedDisplay == CollectedDisplay::Dim;
            std::wstring value = tr(st, on ? "pins.collected_display.dim" : "pins.collected_display.hide");
            if (row.settingId == SET_TELEPORT_KEY) {
                key = "pins.teleport_key";
                on = st.cfg.quickTeleportKey != 0;
                value = on ? st.actionLabel(KeyAction::Teleport) : tr(st, "ui.off");
            } else if (row.settingId == SET_PIN_INFO) {
                key = "pins.pin_info";
                on = st.cfg.pinInfo == PinInfo::Full;
                value = tr(st, on ? "pins.pin_info.full" : "pins.pin_info.simple");
            }
            if (row.settingId == SET_TARGET_MARKER) {
                label(tr(st, "pins.target_marker"), labelX, valueRight - switchWidth - switchGap, ink);
                drawPinSwitch(dc, valueRight, mid, st.cfg.targetMarker);
                continue;
            }
            const float valueEnd = valueRight - switchWidth - switchGap;
            const float valueStart = valueEnd - 112.0f;
            label(tr(st, key), labelX, valueStart - 8.0f, ink);
            label(value, valueStart, valueEnd, ink, DWRITE_TEXT_ALIGNMENT_TRAILING);
            drawPinSwitch(dc, valueRight, mid, on);
        }
    }
    dc->PopAxisAlignedClip();

    if (st.listMaxScroll > 0.0f) {
        const float height = std::max(thumbWidth, listHeight * listHeight / totalHeight);
        const float top = list.top + (listHeight - height) * st.listScroll / st.listMaxScroll;
        m_brush->SetColor(raw(0xFFFFFF, thumbAlpha));
        dc->FillRectangle(D2D1::RectF(right + thumbGap, top, right + thumbGap + thumbWidth, top + height), m_brush.Get());
    }
    m_brush->SetColor(raw(0xFFFFFF, dividerAlpha));
    dc->FillRectangle(D2D1::RectF(inset, 956.0f, right, 957.0f), m_brush.Get());
    const auto& status = st.pinStatus;
    if (st.cfg.overlayEnabled && status.mode == st.cfg.pinMode) {
        wchar_t count[96]{};
        const wchar_t* format = tr(st, status.limited ? "pins.count.limited" : "pins.count");
        std::swprintf(count, std::size(count), format, status.live, status.target);
        drawPinText(dc, count, D2D1::RectF(inset, list.bottom, right, 956.0f),
                    m_pinBody.Get(), 0.0f, raw(status.limited ? warning : text));
    }
    const char* note = st.nativeMap.active ? "pins.apply_on_close" : "pins.hint";
    std::wstring footer = tr(st, note);
    if (st.keyCapture >= 0) {
        footer = std::wstring(tr(st, st.keyCaptureHint)) + L"  ·  " + tr(st, "ui.key_footer");
    }
    drawPinText(dc, footer, D2D1::RectF(inset, 961.0f, right, referenceHeight - 5.0f),
                m_pinBody.Get(), 0.0f, raw(st.nativeMap.active ? text : muted));
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void UiRenderer::renderPinPopup(ID2D1DeviceContext* dc, OverlayAppState& st, IconAtlasManager& icons,
                                const PlayerTelemetry& tel, bool preview) {
    using namespace pin_look;
    if (!m_pinBody) return;
    const auto ref = st.hoveredMarker;
    const Marker* marker = nullptr;
    const Category* category = nullptr;
    if (!preview) {
        marker = st.data.getMarker(ref);
        if (!marker || !st.liveGamePinIds.contains(marker->id)) return;
        category = st.data.getCategory(ref);
        if (!category) return;
    }
    const auto& ds = st.data.mapgenie;
    const auto* region = marker ? ds.nearestRegion(marker->tx, marker->ty) : nullptr;
    const float s = std::min(st.viewH / referenceHeight, st.viewW / (popupWidth + 2.0f * popupGap));
    if (s <= 0.0f) return;

    const float contentWidth = popupWidth - 2.0f * detailPad;
    const auto desc = plainPopupDescription(preview ? std::wstring_view(tr(st, "pins.popup.sample_body"))
                                                    : std::wstring_view(marker->displayDescription()));
    const auto [safeHint, description] = splitSafeHint(desc);
    const auto layoutText = [&](std::wstring_view value, float limit) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        float height = 0.0f;
        if (!value.empty() && SUCCEEDED(m_dwrite->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()),
                                                                 m_pinBody.Get(), contentWidth, limit, &layout))) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics))) height = std::min(metrics.height, limit);
        }
        return std::make_pair(std::move(layout), height);
    };
    const auto [hint, hintHeight] = layoutText(safeHint, referenceHeight / 2.0f);
    const auto [body, bodyHeight] = layoutText(description, descriptionMaxHeight);
    const float hintGap = hintHeight > 0.0f ? 8.0f : 0.0f;
    const bool showTeleport = st.cfg.quickTeleportKey != 0;
    const float height = 2.0f * detailPad + 4.0f * bodyPitch + ruleHeight + 12.0f +
                         hintHeight + hintGap + bodyHeight + (showTeleport ? bodyPitch : 0.0f);
    const auto bounds = st.cfg.popup.rect(st.viewW / s, st.viewH / s, popupWidth, height, popupGap);
    if (preview) {
        st.popupPreviewRect = D2D1::RectF(bounds.left * s, bounds.top * s, bounds.right * s, bounds.bottom * s);
        st.popupPreviewMargin = popupGap * s;
    }
    dc->SetTransform(D2D1::Matrix3x2F::Scale(s, s));
    m_brush->SetColor(raw(panel, panelAlpha));
    dc->FillRectangle(bounds, m_brush.Get());
    const float x = bounds.left + detailPad, right = bounds.right - detailPad;
    float y = bounds.top + detailPad;
    if (category) drawMapGenieIcon(dc, icons, *category, x, y + (bodyPitch - detailIcon) / 2.0f, detailIcon);
    drawPinText(dc, preview ? std::wstring_view(tr(st, "pins.popup.sample_title")) : std::wstring_view(marker->displayTitle()),
                D2D1::RectF(category ? x + detailIconGap : x, y, right, y + bodyPitch),
                m_pinDetailTitle.Get(), titleTracking, raw(text));
    y += bodyPitch;
    auto line = [&](std::wstring_view label, D2D1_COLOR_F ink) {
        drawPinText(dc, label, D2D1::RectF(x, y, right, y + bodyPitch), m_pinRow.Get(), 0.0f, ink);
        y += bodyPitch;
    };
    if (hint && hintHeight > 0.0f) {
        m_brush->SetColor(raw(text));
        dc->DrawTextLayout(D2D1::Point2F(x, y), hint.Get(), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        y += hintHeight + hintGap;
    }
    line(preview ? std::wstring(tr(st, "pins.mode.loot"))
                 : category->displayName() + L"  \u00B7  " + ds.groups[category->groupIndex].displayName(), raw(text));
    line(std::wstring(tr(st, "pins.popup.region")) + L": " +
         (preview ? L"Vice City" : region ? region->wname : L"\u2013"), raw(muted));

    const float solidRight = x + ruleSolid;
    m_brush->SetColor(raw(pink));
    dc->FillRectangle(D2D1::RectF(x, y, m_pinRule ? solidRight : right, y + ruleHeight), m_brush.Get());
    if (m_pinRule) {
        m_pinRule->SetStartPoint(D2D1::Point2F(solidRight, y));
        m_pinRule->SetEndPoint(D2D1::Point2F(right, y));
        dc->FillRectangle(D2D1::RectF(solidRight, y, right, y + ruleHeight), m_pinRule.Get());
    }
    y += ruleHeight + 12.0f;
    if (body && bodyHeight > 0.0f) {
        m_brush->SetColor(raw(text));
        dc->DrawTextLayout(D2D1::Point2F(x, y), body.Get(), m_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        y += bodyHeight;
    }

    std::wstring status = tr(st, marker && marker->collectedCached ? "pins.popup.collected" : "pins.popup.not_collected");
    double wx = 0.0, wy = 0.0;
    if (marker) st.markerWorldPos(*marker, wx, wy);
    status += L"  \u00B7  " + std::wstring(tr(st, "pins.popup.distance")) + L": ";
    status += preview ? L"120 m" : tel.valid ? formatDist(distanceMeters(tel.wx, tel.wy, wx, wy)) : L"\u2013";
    line(status, raw(text));
    if (showTeleport) {
        std::wstring hint = tr(st, "pins.popup.teleport");
        if (hint.starts_with(L"G")) hint.replace(0, 1, st.actionLabel(KeyAction::Teleport));
        line(hint, raw(pink));
    }
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

}  // namespace lmap
