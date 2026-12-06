#pragma once

#include "../../helpers/Color.hpp"

#include <optional>

namespace Render {
    // Liquid Glass / Frost overrides from lerp-blur-v1 set_material; unset fields inherit decoration:lerp_liquid.
    struct SLiquidMaterial {
        std::optional<float>      tint;
        std::optional<CHyprColor> tintColor;
        std::optional<float>      saturation;
        std::optional<float>      rim;
        std::optional<float>      grain;
        std::optional<float>      bezelWidth;

        bool                      operator==(const SLiquidMaterial& o) const = default;
    };
}
