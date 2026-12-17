#pragma once

#include <chrono>
#include <optional>

namespace Monitor {
    // Exponential moving average + upward variance render-time predictor (KWin RenderJournal style).
    class CRenderJournal {
      public:
        using stc = std::chrono::steady_clock;

        void                     record(std::chrono::nanoseconds renderTime, stc::time_point now, bool fromGpu = false);
        std::chrono::nanoseconds predicted() const;
        bool                     hasGpuTiming() const {
            return m_hasGpuTiming;
        }

      private:
        bool                           m_hasGpuTiming = false;
        std::chrono::nanoseconds       m_ema{0};
        std::chrono::nanoseconds       m_variance{0};
        std::optional<stc::time_point> m_lastUpdate;
    };
}
