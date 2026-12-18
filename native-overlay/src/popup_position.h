#pragma once
#include <algorithm>
#include <cmath>
#include <d2d1.h>

namespace lmap {

struct PopupPosition {
    float x = 0.0f, y = 1.0f;

    static float fraction(float value, float fallback) {
        return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
    }

    D2D1_RECT_F rect(float viewW, float viewH, float width, float height, float margin) const {
        width = std::clamp(width, 0.0f, viewW);
        height = std::clamp(height, 0.0f, viewH);
        const float left = offset(viewW - width, margin);
        const float top = offset(viewH - height, margin);
        const float popupLeft = left + fraction(x, 0.0f) * (viewW - width - 2.0f * left);
        const float popupTop = top + fraction(y, 1.0f) * (viewH - height - 2.0f * top);
        return {popupLeft, popupTop, popupLeft + width, popupTop + height};
    }

    void move(float left, float top, float viewW, float viewH, float width, float height, float margin) {
        x = axisFraction(left, viewW - width, margin, x);
        y = axisFraction(top, viewH - height, margin, y);
    }

private:
    static float offset(float space, float margin) {
        return std::min(margin, space / 2.0f);
    }

    static float axisFraction(float position, float space, float margin, float previous) {
        if (space <= 2.0f * margin) return previous;
        return fraction((position - margin) / (space - 2.0f * margin), previous);
    }
};

}  // namespace lmap
