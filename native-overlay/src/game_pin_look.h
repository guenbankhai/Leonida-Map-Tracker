#pragma once
#include <algorithm>
#include <d2d1.h>

namespace lmap::pin_look {

// VISE ui_kit_look.luau, GTA VI reference window 1904 x 1041.
// Reference pixels become DIPs by scaling by the viewport height / 1041.
constexpr float referenceHeight = 1041.0f;
constexpr unsigned text = 0xF9F9F9, panel = 0x20202C, pink = 0xFD8AB4;
constexpr unsigned warning = 0xFFC477;
constexpr unsigned muted = 0xA5A3A6, switchEdge = 0x25222F, highlightEnd = 0x6E6B72;
constexpr float panelAlpha = 0.96f, dividerAlpha = 0.13f, thumbAlpha = 0.22f;
constexpr float tabFillAlpha = 0.09f, tabEdgeAlpha = 0.20f, switchOffAlpha = 0.30f;
constexpr float highlightSolid = 0.42f;  // ui_kit_parts.luau
constexpr float panelWidth = 540.0f, inset = 33.0f, titleTop = 32.0f;
constexpr float titleCap = 25.0f, titleTracking = 0.35f;
constexpr float tabTop = 74.0f, tabHeight = 34.0f, tabGap = 5.0f;
constexpr float tabCap = 18.0f, tabTracking = 0.5f;
constexpr float listTop = 166.0f, listBottom = 930.0f;
constexpr float rowPitch = 61.5f, highlightHeight = 60.0f, lineHeight = 1.5f;
constexpr float rowCap = 17.0f, rowTracking = 0.9f, rowInset = 16.0f;
constexpr float iconSize = 24.0f, checkboxSize = 24.0f, thumbWidth = 8.0f, thumbGap = 8.0f;
constexpr float switchWidth = 62.0f, switchHeight = 28.0f, knobSize = 19.0f, switchGap = 26.0f;
constexpr float knobOnOffset = 16.0f, knobOffOffset = 17.0f, switchInset = 1.5f;
constexpr float detailTitleCap = 24.0f, detailIcon = 30.0f, detailIconGap = 60.0f;
constexpr float detailPad = 25.0f, ruleHeight = 2.0f, ruleSolid = 227.0f;
constexpr float bodyCap = 17.0f, bodyPitch = 37.0f;

// The popup uses the HUD panel width, with four lines of description at most.
constexpr float popupWidth = 520.0f, popupGap = 22.0f;
constexpr float descriptionMaxHeight = 4.0f * bodyPitch;

}  // namespace lmap::pin_look
