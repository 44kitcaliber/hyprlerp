#include <managers/input/EdgeRevealGesture.hpp>

#include <gtest/gtest.h>

using namespace Input;

static CEdgeRevealGesture::SSample at(eRevealEdge edge, int64_t t, bool pushing = false, bool held = false) {
    return {.edge = edge, .pushing = pushing, .buttonsHeld = held, .timeMs = t};
}

TEST(EdgeRevealGesture, OffNeverFires) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_OFF, 450);

    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 0)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 5000)), REVEAL_EDGE_NONE);
    EXPECT_FALSE(g.dwellDeadline().has_value());
}

TEST(EdgeRevealGesture, DwellFiresOnceAfterDelay) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_DWELL, 450);

    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 1000)), REVEAL_EDGE_NONE);
    ASSERT_TRUE(g.dwellDeadline().has_value());
    EXPECT_EQ(*g.dwellDeadline(), 1450);

    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 1449)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 1450)), REVEAL_EDGE_BOTTOM);
    // no repeat while the pointer stays at the edge
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 3000)), REVEAL_EDGE_NONE);
    EXPECT_FALSE(g.dwellDeadline().has_value());

    // leaving and coming back starts over
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_NONE, 3100)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_TOP, 3200)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_TOP, 3650)), REVEAL_EDGE_TOP);
}

TEST(EdgeRevealGesture, DwellNeedsContinuousStay) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_DWELL, 450);

    // a game cursor sweeping across the edge repeatedly never reveals
    for (int64_t t = 0; t < 5000; t += 400) {
        EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, t)), REVEAL_EDGE_NONE);
        EXPECT_EQ(g.onSample(at(REVEAL_EDGE_NONE, t + 200)), REVEAL_EDGE_NONE);
    }
}

TEST(EdgeRevealGesture, HeldButtonBlocksAndRestartsDwell) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_DWELL, 450);

    // edge panning / dragging with a button held
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 0, false, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 2000, false, true)), REVEAL_EDGE_NONE);
    // released: the dwell counts from the last held sample
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 2100)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 2449)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 2450)), REVEAL_EDGE_BOTTOM);
}

TEST(EdgeRevealGesture, DoubleBumpByPushingAgain) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_DOUBLE_BUMP, 450);

    // arrive pushing, keep pushing: still one bump
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 0, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 16, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 32, true)), REVEAL_EDGE_NONE);
    // resting never fires in this mode
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 200)), REVEAL_EDGE_NONE);
    EXPECT_FALSE(g.dwellDeadline().has_value());
    // push again after a pause
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 300, true)), REVEAL_EDGE_BOTTOM);
}

TEST(EdgeRevealGesture, DoubleBumpByLeavingAndReturning) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_DOUBLE_BUMP, 450);

    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_TOP, 0, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_NONE, 100)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_TOP, 400, true)), REVEAL_EDGE_TOP);
}

TEST(EdgeRevealGesture, DoubleBumpTooSlowOrOtherEdge) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_DOUBLE_BUMP, 450);

    // second bump outside the window just becomes the new first bump
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 0, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 1000, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 1300, true)), REVEAL_EDGE_BOTTOM);

    // bumps on different edges do not pair up
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_NONE, 2000)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_TOP, 2100, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_NONE, 2200)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 2400, true)), REVEAL_EDGE_NONE);
}

TEST(EdgeRevealGesture, DoubleBumpIgnoresDrags) {
    CEdgeRevealGesture g;
    g.configure(EDGE_REVEAL_DOUBLE_BUMP, 450);

    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 0, true, true)), REVEAL_EDGE_NONE);
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 300, true, true)), REVEAL_EDGE_NONE);
    // the first bump without a button is only the first
    EXPECT_EQ(g.onSample(at(REVEAL_EDGE_BOTTOM, 600, true)), REVEAL_EDGE_NONE);
}
