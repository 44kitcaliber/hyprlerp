#pragma once

#include "../desktop/DesktopTypes.hpp"
#include "../helpers/math/Math.hpp"

namespace Render {
    // Subtracts opaque, non-animating windows stacked above `owner` from `pixelDamage`
    // before scheduling a monitor frame so covered background clients cause zero idle wakes.
    void cullOccludedWindowDamage(const PHLWINDOW& owner, const PHLMONITOR& m, CRegion& pixelDamage);
}
