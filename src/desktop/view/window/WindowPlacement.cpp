#include "WindowPlacement.hpp"
#include "WindowBackend.hpp"

using namespace Desktop::View;

eWindowPlacement Desktop::View::placementFromTiledEdges(uint8_t edges) {
    const bool LEFT   = edges & TILED_EDGE_LEFT;
    const bool RIGHT  = edges & TILED_EDGE_RIGHT;
    const bool TOP    = edges & TILED_EDGE_TOP;
    const bool BOTTOM = edges & TILED_EDGE_BOTTOM;

    if (LEFT == RIGHT)
        return WINDOW_PLACEMENT_NONE;
    if (TOP && BOTTOM)
        return LEFT ? WINDOW_PLACEMENT_LEFT_HALF : WINDOW_PLACEMENT_RIGHT_HALF;
    if (TOP)
        return LEFT ? WINDOW_PLACEMENT_TOP_LEFT_QUARTER : WINDOW_PLACEMENT_TOP_RIGHT_QUARTER;
    if (BOTTOM)
        return LEFT ? WINDOW_PLACEMENT_BOTTOM_LEFT_QUARTER : WINDOW_PLACEMENT_BOTTOM_RIGHT_QUARTER;
    return WINDOW_PLACEMENT_NONE;
}

std::string_view Desktop::View::placementName(eWindowPlacement placement) {
    switch (placement) {
        case WINDOW_PLACEMENT_NONE: return "";
        case WINDOW_PLACEMENT_LEFT_HALF: return "left-half";
        case WINDOW_PLACEMENT_RIGHT_HALF: return "right-half";
        case WINDOW_PLACEMENT_TOP_LEFT_QUARTER: return "top-left-quarter";
        case WINDOW_PLACEMENT_TOP_RIGHT_QUARTER: return "top-right-quarter";
        case WINDOW_PLACEMENT_BOTTOM_LEFT_QUARTER: return "bottom-left-quarter";
        case WINDOW_PLACEMENT_BOTTOM_RIGHT_QUARTER: return "bottom-right-quarter";
        case WINDOW_PLACEMENT_TILED: return "tiled";
        case WINDOW_PLACEMENT_MAXIMIZED: return "maximized";
        case WINDOW_PLACEMENT_FULLSCREEN: return "fullscreen";
    }
    return "";
}
