#pragma once

#include <cstdint>
#include <string_view>

namespace Desktop::View {
    // Where the compositor itself put a window. Snap placements are stored on the window and cleared
    // by any interactive or client-driven move/resize; tiled, maximized (including the zoom button)
    // and fullscreen are derived from layout and fullscreen state.
    enum eWindowPlacement : uint8_t {
        WINDOW_PLACEMENT_NONE = 0,
        WINDOW_PLACEMENT_LEFT_HALF,
        WINDOW_PLACEMENT_RIGHT_HALF,
        WINDOW_PLACEMENT_TOP_LEFT_QUARTER,
        WINDOW_PLACEMENT_TOP_RIGHT_QUARTER,
        WINDOW_PLACEMENT_BOTTOM_LEFT_QUARTER,
        WINDOW_PLACEMENT_BOTTOM_RIGHT_QUARTER,
        WINDOW_PLACEMENT_TILED,
        WINDOW_PLACEMENT_MAXIMIZED,
        WINDOW_PLACEMENT_FULLSCREEN,
    };

    eWindowPlacement placementFromTiledEdges(uint8_t edges);
    std::string_view placementName(eWindowPlacement placement);
}
