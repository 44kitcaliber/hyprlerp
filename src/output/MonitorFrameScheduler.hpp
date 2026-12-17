#pragma once

#include "Monitor.hpp"
#include "RenderJournal.hpp"
#include "../render/SyncFDManager.hpp"

#include <chrono>

namespace Monitor {
    class CMonitorFrameScheduler {
      public:
        using stc = std::chrono::steady_clock;

        CMonitorFrameScheduler(PHLMONITOR m);

        CMonitorFrameScheduler(const CMonitorFrameScheduler&)            = delete;
        CMonitorFrameScheduler(CMonitorFrameScheduler&&)                 = delete;
        CMonitorFrameScheduler& operator=(const CMonitorFrameScheduler&) = delete;
        CMonitorFrameScheduler& operator=(CMonitorFrameScheduler&&)      = delete;

        void                    onSyncFired();
        void                    onPresented();
        void                    onFrame();
        void                    recordRenderTime(std::chrono::nanoseconds renderTime, stc::time_point now, bool fromGpu = false) {
            m_journal.record(renderTime, now, fromGpu);
        }
        std::chrono::nanoseconds predictedRenderTime() const {
            return m_journal.predicted();
        }

      private:
        bool                       canRender();
        void                       onFinishRender();
        bool                       newSchedulingEnabled();

        bool                       m_renderAtFrame      = true;
        bool                       m_pendingThird       = false;
        int                        m_tripleBufferFrames = 0;
        stc::time_point            m_lastRenderBegun;
        CRenderJournal             m_journal;

        PHLMONITORREF              m_monitor;

        UP<Render::ISyncFDManager> m_sync;

        WP<CMonitorFrameScheduler> m_self;

        friend class CMonitor;
    };
}
