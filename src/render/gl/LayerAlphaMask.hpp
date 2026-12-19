#pragma once

#include "../../desktop/DesktopTypes.hpp"
#include "../../helpers/math/Math.hpp"
#include "../Texture.hpp"

#include <cstdint>
#include <optional>

class CWLSurfaceResource;

namespace Render::GL::LayerAlphaMask {

    constexpr int   TILE_SIZE_PX        = 64;
    constexpr float MAX_KEEP_AREA_RATIO = 0.75F;

    struct STileMaskResult {
        bool    valid        = false;
        bool    fullCoverage = false;
        bool    empty        = false;
        CRegion nonEmptyBufRect; // in buffer pixel coords [0..srcW] x [0..srcH]
    };

    // Pure helper for unit testing: builds a buffer-space non-empty tile region from an RGBA8 tile grid.
    STileMaskResult buildTileRegion(const uint8_t* rgba, int gridW, int gridH, int srcW, int srcH, int tileSize = TILE_SIZE_PX);

    // Async 2-pass bilinear alpha max-pool + PBO readback for large static ARGB layer surfaces.
    // Must be called with an active GL context during normal main-surface rendering.
    void update(const PHLLS& layer, const SP<Render::ITexture>& tex);

    // Returns a windowBox-space clip region of non-empty tiles if a valid sparse mask exists for the
    // current commit/texture, or std::nullopt when the full surface must be drawn.
    // Returns an empty CRegion (has_value() && empty()) if the layer is 100% alpha == 0.
    std::optional<CRegion> nonEmptyRegion(const PHLLS& layer, const SP<Render::ITexture>& tex, const SP<CWLSurfaceResource>& surface, const CBox& windowBox);

    void                   cleanup();

}
