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

    if (!m_lastUpdate.has_value()) {
        m_lastUpdate = now;
        m_ema        = renderTime;
        m_variance   = std::chrono::nanoseconds(0);
        return;
    }

    const auto dt = std::max(now - *m_lastUpdate, std::chrono::nanoseconds(0));
    m_lastUpdate  = now;

    // After a long idle gap (>500ms) the GPU wakes from RC6 and takes longer on the first frame;
    // reset the EMA gently without poisoning variance for seconds.
    if (dt > std::chrono::milliseconds(500)) {
        m_ema      = mixDuration(renderTime, m_ema, 0.5);
        m_variance = mixDuration(std::chrono::nanoseconds(0), m_variance, 0.5);
        return;
    }

    constexpr double varianceTimeConstantNs = 1'500'000'000.0;
    const double     varianceRatio          = std::clamp(dt.count() / varianceTimeConstantNs, 0.005, 0.2);
    const auto       renderDiff             = std::max(renderTime - m_ema, std::chrono::nanoseconds(0));
    m_variance                              = std::max(mixDuration(renderDiff, m_variance, varianceRatio), renderDiff);

    constexpr double emaTimeConstantNs = 400'000'000.0;
    const double     emaRatio          = std::clamp(dt.count() / emaTimeConstantNs, 0.02, 1.0);
    m_ema                              = mixDuration(renderTime, m_ema, emaRatio);
}

std::chrono::nanoseconds CRenderJournal::predicted() const {
    return m_ema + m_variance;
}
