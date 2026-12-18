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
        std::chrono::nanoseconds ema() const {
            return m_ema;
        }
        bool hasGpuTiming() const {
            return m_hasGpuTiming;
        }
        bool hasSamples() const {
            return m_lastUpdate.has_value();
        }

      private:
        bool                           m_hasGpuTiming = false;
        std::chrono::nanoseconds       m_ema{0};
        std::chrono::nanoseconds       m_variance{0};
        std::optional<stc::time_point> m_lastUpdate;
    };
}
