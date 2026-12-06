#include <gtest/gtest.h>

#include <protocols/LerpBlur.hpp>
#include <protocols/types/SurfaceState.hpp>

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

// The blur state rides the surface state queue: a commit that waits for its buffer keeps the
// blur state it was committed with, while the next frame's requests build up separately.
TEST(LerpBlurMaterial, CommitStateTravelsWithItsSurfaceState) {
    SSurfaceState pending;
    auto          first           = makeShared<SLerpBlurCommit>();
    first->shapes                 = {Render::SBlurShape{.box = {0, 0, 100, 40}, .radius = 8.F}};
    pending.lerpBlur              = first;
    pending.updated.bits.lerpBlur = true;

    SSurfaceState queued = pending; // what wl_surface.commit enqueues
    pending.reset();
    EXPECT_FALSE(pending.lerpBlur);
    EXPECT_FALSE(pending.updated.bits.lerpBlur);

    // The client already sends the next frame's shapes before the queued state applies.
    auto second                   = makeShared<SLerpBlurCommit>();
    second->shapes                = {Render::SBlurShape{.box = {0, 0, 100, 200}, .radius = 8.F}};
    pending.lerpBlur              = second;
    pending.updated.bits.lerpBlur = true;

    SSurfaceState current;
    current.updateFrom(queued);
    ASSERT_TRUE(current.updated.bits.lerpBlur);
    ASSERT_TRUE(current.lerpBlur);
    EXPECT_EQ(current.lerpBlur->shapes.front().box.height, 40);

    // A commit without blur requests keeps what is applied and reports no blur change.
    SSurfaceState plain;
    current.updateFrom(plain);
    EXPECT_FALSE(current.updated.bits.lerpBlur);
    EXPECT_EQ(current.lerpBlur, first);

    // Merged states (synced subsurfaces, dropped fifo states) keep the newest blur state.
    SSurfaceState merged = queued;
    merged.mergeFrom(pending);
    EXPECT_EQ(merged.lerpBlur, second);
}
