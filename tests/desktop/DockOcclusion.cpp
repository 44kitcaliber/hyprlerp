#include <desktop/DockOcclusion.hpp>

#include <gtest/gtest.h>

TEST(Desktop, dockRectOccluded) {
    // 1920x1080 logical monitor at (0, 0), centered dock 600x72 at bottom -> y in [1008, 1080], x in [660, 1260]
    const Desktop::SDockRect dock{.x = 660.0, .w = 600.0, .h = 72.0};

    // Tiled window on active workspace always occludes
    EXPECT_TRUE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .floating = false, .x = 0, .y = 0, .w = 500, .h = 500}));

    // Fullscreen floating window always occludes
    EXPECT_TRUE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .floating = true, .fullscreen = true, .x = 0, .y = 0, .w = 500, .h = 500}));

    // Floating window clear above dock
    EXPECT_FALSE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .floating = true, .x = 700, .y = 200, .w = 500, .h = 808}));

    // Floating window overlapping dock by 1px vertically
    EXPECT_TRUE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .floating = true, .x = 700, .y = 200, .w = 500, .h = 809}));

    // Floating window at bottom but horizontally to the left of centered dock
    EXPECT_FALSE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .floating = true, .x = 100, .y = 800, .w = 560, .h = 280}));

    // Floating window at bottom overlapping centered dock horizontally
    EXPECT_TRUE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .floating = true, .x = 100, .y = 800, .w = 561, .h = 280}));

    // Hidden / minimized / unmapped windows never occlude
    EXPECT_FALSE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .minimized = true, .floating = false}));
    EXPECT_FALSE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = true, .hidden = true, .floating = false}));
    EXPECT_FALSE(Desktop::dockRectOccluded(0, 0, 1920, 1080, dock, {.mapped = false, .floating = false}));

    // Offset secondary monitor (1920, 0)
    EXPECT_FALSE(Desktop::dockRectOccluded(1920, 0, 1920, 1080, dock, {.mapped = true, .floating = true, .x = 700, .y = 900, .w = 500, .h = 180}));
    EXPECT_TRUE(Desktop::dockRectOccluded(1920, 0, 1920, 1080, dock, {.mapped = true, .floating = true, .x = 2620, .y = 900, .w = 500, .h = 180}));
}
