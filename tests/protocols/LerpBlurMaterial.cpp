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

TEST(LerpBlurMaterial, LensDecodesAndInherits) {
    Render::SLiquidMaterial m;
    ASSERT_TRUE(decodeLens(m, wl_fixed_from_int(-1), wl_fixed_from_int(-1), wl_fixed_from_int(-1), 0));
    EXPECT_EQ(m, Render::SLiquidMaterial{});
    EXPECT_FALSE(m.hasLens());

    ASSERT_TRUE(decodeLens(m, wl_fixed_from_double(6.0), wl_fixed_from_double(53.0), wl_fixed_from_double(0.9), 2));
    EXPECT_NEAR(*m.blur, 6.F, 1e-3F);
    EXPECT_NEAR(*m.thickness, 53.F, 1e-3F);
    EXPECT_FLOAT_EQ(*m.dispersion, 0.5F);
    EXPECT_EQ(m.profile, Render::LIQUID_PROFILE_SQUIRCLE);
    EXPECT_TRUE(m.hasLens());

    EXPECT_FALSE(decodeLens(m, 0, 0, 0, 3));
}

TEST(LerpBlurMaterial, MaterialAndLensAreIndependent) {
    Render::SLiquidMaterial m = decodeMaterial(wl_fixed_from_double(0.2), 0, wl_fixed_from_int(-1), wl_fixed_from_int(-1), wl_fixed_from_int(-1), wl_fixed_from_int(-1));
    ASSERT_TRUE(decodeLens(m, wl_fixed_from_double(6.0), wl_fixed_from_int(-1), wl_fixed_from_int(-1), 1));
    EXPECT_NEAR(*m.tint, 0.2F, 1e-3F);
    EXPECT_NEAR(*m.blur, 6.F, 1e-3F);
    EXPECT_FALSE(m.thickness.has_value());
    EXPECT_EQ(m.profile, Render::LIQUID_PROFILE_CONVEX);
}

TEST(LerpBlurMaterial, ReachCoversLargestLens) {
    Render::SLiquidMaterialReach r;
    Render::liquidAddReach(r, Render::SLiquidMaterial{});
    EXPECT_EQ(r, Render::SLiquidMaterialReach{});

    Render::SLiquidMaterial a;
    a.blur      = 6.F;
    a.thickness = 53.F;
    Render::SLiquidMaterial b;
    b.thickness  = 20.F;
    b.dispersion = 0.1F;
    Render::liquidAddReach(r, a);
    Render::liquidAddReach(r, b);
    EXPECT_FLOAT_EQ(r.blur, 6.F);
    EXPECT_FLOAT_EQ(r.thickness, 53.F);
    EXPECT_FLOAT_EQ(r.dispersion, 0.1F);
}
