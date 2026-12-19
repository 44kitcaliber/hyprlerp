#pragma once

#include "../../desktop/DesktopTypes.hpp"
#include "../Texture.hpp"

#include <cstdint>

class CWLSurfaceResource;

namespace Render::GL::WindowOpaqueProbe {

    // Pure helper for unit testing: returns true iff every tile in the RGBA8 grid has alpha == 255.
    bool isGridAllOpaque(const uint8_t* rgba, int gridW, int gridH);

    // Async 2-pass bit-exact GLES 3.2+ textureGather min-alpha probe + 2KB PBO readback for
    // ARGB Wayland windows that omit wl_surface.set_opaque_region.
    // Must be called with an active GL context during normal main-surface rendering.
    void update(const PHLWINDOW& window, const SP<CWLSurfaceResource>& surface, const SP<Render::ITexture>& tex);

    // Returns true iff the window's current commit/buffer/crop has been bit-exact verified all-opaque.
    // Instantly returns false on any commitSerial, texture, buffer-size, or crop change.
    bool isOpaque(const PHLWINDOW& window, const SP<CWLSurfaceResource>& surface);

    void cleanup();

}
