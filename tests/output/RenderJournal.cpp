#include <gtest/gtest.h>

#include <output/RenderJournal.hpp>

using namespace Monitor;
using namespace std::chrono_literals;

TEST(RenderJournal, singleOutlierDoesNotPoisonPredictedRenderTime) {
    CRenderJournal journal;
    auto           t = CRenderJournal::stc::now();

    for (int i = 0; i < 12; ++i) {
        journal.record(3ms, t, true);
        t += 16ms;
    }

    // One 30ms client-fence spike must not pin predicted() near 45ms.
    journal.record(30ms, t, true);
    t += 16ms;
    journal.record(3ms, t, true);

    EXPECT_LT(journal.predicted(), 10ms);
}

TEST(RenderJournal, sustainedHeavyFramesImmediatelyRaisePrediction) {
    CRenderJournal journal;
    auto           t = CRenderJournal::stc::now();

    for (int i = 0; i < 10; ++i) {
        journal.record(3ms, t, true);
        t += 16ms;
    }

    // Two consecutive heavy 12ms frames must raise prediction immediately.
    journal.record(12ms, t, true);
    t += 16ms;
    journal.record(12ms, t, true);

    EXPECT_GE(journal.predicted(), 11ms);
}

TEST(RenderJournal, recoversPromptlyAfterHeavyBurstEnds) {
    CRenderJournal journal;
    auto           t = CRenderJournal::stc::now();

    for (int i = 0; i < 8; ++i) {
        journal.record(14ms, t, true);
        t += 16ms;
    }
    EXPECT_GE(journal.predicted(), 13ms);

    // 16 light frames (~0.26s at 60Hz) flush the sliding window completely.
    for (int i = 0; i < 16; ++i) {
        journal.record(3ms, t, true);
        t += 16ms;
    }

    EXPECT_LT(journal.predicted(), 6ms);
}
