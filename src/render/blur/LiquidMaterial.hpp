#pragma once

#include "../../helpers/Color.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace Render {
    // Edge refraction profile of Liquid Glass. CONVEX is the built-in Lerp lens; SQUIRCLE follows the
    // displacement of a convex squircle rim h(t) = (1 - (1 - t)^4)^(1/4) refracted by n = 1.5 glass.
    enum eLiquidProfile : uint8_t {
        LIQUID_PROFILE_INHERIT  = 0,
        LIQUID_PROFILE_CONVEX   = 1,
        LIQUID_PROFILE_SQUIRCLE = 2,
    };

    // Liquid Glass / Frost overrides from lerp-blur-v1 set_material and set_lens; unset fields inherit
    // decoration:lerp_liquid. Lengths (bezelWidth, blur, thickness) are logical pixels and are not
    // rescaled by monitor resolution or shape size, unlike the inherited global values.
    struct SLiquidMaterial {
        std::optional<float>      tint;
        std::optional<CHyprColor> tintColor;
        std::optional<float>      saturation;
        std::optional<float>      rim;
        std::optional<float>      grain;
        std::optional<float>      bezelWidth;

        std::optional<float>      blur;
        std::optional<float>      thickness;
        std::optional<float>      dispersion;
        eLiquidProfile            profile = LIQUID_PROFILE_INHERIT;

        bool                      hasLens() const {
            return blur || thickness || dispersion || profile != LIQUID_PROFILE_INHERIT;
        }

        bool operator==(const SLiquidMaterial& o) const = default;
    };

    // Largest blur radius, thickness (logical pixels) and dispersion any live surface asked for through
    // set_lens. Damage expansion is global, so it has to cover the maximum.
    struct SLiquidMaterialReach {
        float blur       = 0.F;
        float thickness  = 0.F;
        float dispersion = 0.F;

        bool  operator==(const SLiquidMaterialReach& o) const = default;
    };

    inline SLiquidMaterialReach& liquidMaterialReach() {
        static SLiquidMaterialReach reach;
        return reach;
    }

    inline void liquidAddReach(SLiquidMaterialReach& r, const SLiquidMaterial& m) {
        r.blur       = std::max(r.blur, m.blur.value_or(0.F));
        r.thickness  = std::max(r.thickness, m.thickness.value_or(0.F));
        r.dispersion = std::max(r.dispersion, m.dispersion.value_or(0.F));
    }
}
