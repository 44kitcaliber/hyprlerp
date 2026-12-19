#include <gtest/gtest.h>

#include <render/gl/LayerAlphaMask.hpp>

using namespace Render::GL::LayerAlphaMask;

TEST(RenderLayerAlphaMask, emptyLayerReturnsEmptyMask) {
    std::vector<uint8_t> rgba(30 * 17 * 4, 0);
    const auto           res = buildTileRegion(rgba.data(), 30, 17, 1920, 1080);

    EXPECT_TRUE(res.valid);
    EXPECT_TRUE(res.empty);
    EXPECT_FALSE(res.fullCoverage);
    EXPECT_TRUE(res.nonEmptyBufRect.empty());
}

TEST(RenderLayerAlphaMask, sparseCornerIconsProduceTightRegion) {
    // Simulates lerp-desktop (1920x1080) with icons only in top-right 3x4 tiles.
    constexpr int        gridW = 30;
    constexpr int        gridH = 17;
    std::vector<uint8_t> rgba(gridW * gridH * 4, 0);
    for (int y = 1; y <= 4; ++y) {
        for (int x = 27; x <= 29; ++x)
            rgba[(y * gridW + x) * 4 + 3] = 255;
    }

    auto res = buildTileRegion(rgba.data(), gridW, gridH, 1920, 1080);
    ASSERT_TRUE(res.valid);
    EXPECT_FALSE(res.empty);
    EXPECT_FALSE(res.fullCoverage);

    const CBox ext = res.nonEmptyBufRect.getExtents();
    EXPECT_EQ(ext.x, 27 * 64);
    EXPECT_EQ(ext.y, 1 * 64);
    EXPECT_EQ(ext.w, 3 * 64);
    EXPECT_EQ(ext.h, 4 * 64);
    // Everything outside the top-right corner must be skipped.
    EXPECT_TRUE(res.nonEmptyBufRect.copy().intersect(CBox{0, 0, 1500, 1080}).empty());
}

TEST(RenderLayerAlphaMask, mostlyOpaqueLayerMarksFullCoverage) {
    constexpr int        gridW = 30;
    constexpr int        gridH = 17;
    std::vector<uint8_t> rgba(gridW * gridH * 4, 255);

    const auto           res = buildTileRegion(rgba.data(), gridW, gridH, 1920, 1080);
    EXPECT_TRUE(res.valid);
    EXPECT_FALSE(res.empty);
    EXPECT_TRUE(res.fullCoverage);
}

TEST(RenderLayerAlphaMask, clipsPartialRightAndBottomTilesToSourceBounds) {
    constexpr int        gridW = 30;
    constexpr int        gridH = 17; // 17 * 64 = 1088 > 1080
    std::vector<uint8_t> rgba(gridW * gridH * 4, 0);
    rgba[(16 * gridW + 29) * 4 + 3] = 255;

    auto res = buildTileRegion(rgba.data(), gridW, gridH, 1920, 1080);
    ASSERT_TRUE(res.valid);
    EXPECT_FALSE(res.empty);
    EXPECT_FALSE(res.fullCoverage);

    const CBox ext = res.nonEmptyBufRect.getExtents();
    EXPECT_EQ(ext.x, 29 * 64);
    EXPECT_EQ(ext.y, 16 * 64);
    EXPECT_EQ(ext.w, 64);
    EXPECT_EQ(ext.h, 1080 - 16 * 64);
}
