#pragma once
#include <cmath>

namespace lmap {

inline double distanceMeters(double wx1, double wy1, double wx2, double wy2) {
    return std::hypot(wx2 - wx1, wy2 - wy1);
}

}  // namespace lmap
