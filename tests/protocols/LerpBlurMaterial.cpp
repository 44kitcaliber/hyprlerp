#include <gtest/gtest.h>

#include <protocols/LerpBlur.hpp>

#include <wayland-util.h>

TEST(LerpBlurMaterial, NegativeAndZeroAlphaInherit) {
    const auto M = decodeMaterial(wl_fixed_from_int(-1), 0x0012345, wl_fixed_from_int(-1), wl_fixed_from_int(-1), wl_fixed_from_int(-1), wl_fixed_from_int(-1));
    EXPECT_EQ(M, Render::SLiquidMaterial{});
}

TEST(LerpBlurMaterial, ValuesAreDecodedAndClamped) {
    const auto M = decodeMaterial(wl_fixed_from_double(0.39), 0xFF474749, wl_fixed_from_double(1.8), wl_fixed_from_double(5.0), wl_fixed_from_double(3.0), wl_fixed_from_double(17.0));
    ASSERT_TRUE(M.tint.has_value());
    EXPECT_NEAR(*M.tint, 0.39F, 1e-3F);
    ASSERT_TRUE(M.tintColor.has_value());
    EXPECT_NEAR(M.tintColor->r, 0x47 / 255.0, 1e-3);
    EXPECT_NEAR(M.tintColor->g, 0x47 / 255.0, 1e-3);
    EXPECT_NEAR(M.tintColor->b, 0x49 / 255.0, 1e-3);
    ASSERT_TRUE(M.saturation.has_value());
    EXPECT_NEAR(*M.saturation, 1.8F, 1e-3F);
    EXPECT_FLOAT_EQ(*M.rim, 2.F);
    EXPECT_FLOAT_EQ(*M.grain, 1.F);
    EXPECT_NEAR(*M.bezelWidth, 17.F, 1e-3F);
}

TEST(LerpBlurMaterial, ShapesCompareByMaterial) {
    Render::SBlurShape a{.box = {0, 0, 10, 10}, .radius = 4.F};
    Render::SBlurShape b = a;
    EXPECT_EQ(a, b);
    b.material.tint = 0.2F;
    EXPECT_NE(a, b);
}
