#pragma once

#include "../desktop/DesktopTypes.hpp"
#include "../helpers/math/CornerRadii.hpp"
#include "../helpers/math/Math.hpp"

namespace Render {
    // Subtracts the four rounded corner bounding squares of `box` from `region`.
    // Radii are in physical pixels; divide by `scale` when `region`/`box` are in logical space.
    void subtractRoundedCorners(CRegion& region, const CBox& box, const Math::SCornerRadii& physRadii, double scale = 1.0, double aaMargin = 1.0);

    // Subtracts opaque, non-animating windows stacked above `owner` from `pixelDamage`
    // before scheduling a monitor frame so covered background clients cause zero idle wakes.
    void cullOccludedWindowDamage(const PHLWINDOW& owner, const PHLMONITOR& m, CRegion& pixelDamage);
}
