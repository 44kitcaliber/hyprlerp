#include "RenderJournal.hpp"

#include <algorithm>
#include <cmath>

using namespace Monitor;

namespace {
    std::chrono::nanoseconds mixDuration(std::chrono::nanoseconds a, std::chrono::nanoseconds b, double ratio) {
        return std::chrono::nanoseconds(static_cast<int64_t>(std::llround(a.count() * ratio + b.count() * (1.0 - ratio))));
    }
}

void CRenderJournal::record(std::chrono::nanoseconds renderTime, stc::time_point now, bool fromGpu) {
    if (renderTime.count() < 0)
        return;

    if (fromGpu)
        m_hasGpuTiming = true;

    // Clamp outlier spikes (e.g. suspend/wake) to 100ms so the EMA doesn't get poisoned.
    renderTime = std::min(renderTime, std::chrono::nanoseconds(100'000'000));

    const auto dt = m_lastUpdate ? std::max(now - *m_lastUpdate, std::chrono::nanoseconds(0)) : std::chrono::nanoseconds(10'000'000'000LL);
    m_lastUpdate  = now;

    constexpr double varianceTimeConstantNs = 6'000'000'000.0;
    const double     varianceRatio          = std::clamp(dt.count() / varianceTimeConstantNs, 0.001, 0.1);
    const auto       renderDiff             = std::max(renderTime - m_ema, std::chrono::nanoseconds(0));
    m_variance                              = std::max(mixDuration(renderDiff, m_variance, varianceRatio), renderDiff);

    constexpr double emaTimeConstantNs = 500'000'000.0;
    const double     emaRatio          = std::clamp(dt.count() / emaTimeConstantNs, 0.01, 1.0);
    m_ema                              = mixDuration(renderTime, m_ema, emaRatio);
}

std::chrono::nanoseconds CRenderJournal::predicted() const {
    return m_ema + m_variance * 2;
}
