#pragma once
#include <cmath>

namespace lmap {

struct WorldPoint {
    double x = 0.0, y = 0.0, z = 0.0;
    bool operator==(const WorldPoint&) const = default;
};

inline double distanceMeters(double wx1, double wy1, double wx2, double wy2) {
    return std::hypot(wx2 - wx1, wy2 - wy1);
}

}  // namespace lmap
