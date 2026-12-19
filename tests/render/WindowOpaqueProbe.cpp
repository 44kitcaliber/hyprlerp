#include <gtest/gtest.h>

#include <render/gl/WindowOpaqueProbe.hpp>

using namespace Render::GL::WindowOpaqueProbe;

TEST(RenderWindowOpaqueProbe, allOpaqueGridReturnsTrue) {
    std::vector<uint8_t> rgba(30 * 17 * 4, 255);
    EXPECT_TRUE(isGridAllOpaque(rgba.data(), 30, 17));
}

TEST(RenderWindowOpaqueProbe, singleTranslucentTileRejectsOpaque) {
    std::vector<uint8_t> rgba(30 * 17 * 4, 255);
    rgba[(8 * 30 + 14) * 4 + 3] = 254;
    EXPECT_FALSE(isGridAllOpaque(rgba.data(), 30, 17));
}

TEST(RenderWindowOpaqueProbe, invalidDimensionsReturnFalse) {
    std::vector<uint8_t> rgba(16, 255);
    EXPECT_FALSE(isGridAllOpaque(nullptr, 2, 2));
    EXPECT_FALSE(isGridAllOpaque(rgba.data(), 0, 2));
    EXPECT_FALSE(isGridAllOpaque(rgba.data(), 2, 0));
}
