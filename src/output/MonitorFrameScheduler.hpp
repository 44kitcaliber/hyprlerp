#pragma once

#include "Monitor.hpp"
#include "RenderJournal.hpp"
#include "../render/SyncFDManager.hpp"

#include <chrono>

namespace EventLoop {
    class CEventLoopTimer;
}

namespace Monitor {
    class CMonitorFrameScheduler {
      public:
        using stc = std::chrono::steady_clock;

        CMonitorFrameScheduler(PHLMONITOR m);
        ~CMonitorFrameScheduler();

        CMonitorFrameScheduler(const CMonitorFrameScheduler&)            = delete;
        CMonitorFrameScheduler(CMonitorFrameScheduler&&)                 = delete;
        CMonitorFrameScheduler& operator=(const CMonitorFrameScheduler&) = delete;
        CMonitorFrameScheduler& operator=(CMonitorFrameScheduler&&)      = delete;

        void                    onSyncFired();
        void                    onPresented(stc::time_point presentTime = stc::now());
        void                    onFrame();
        void                    recordRenderTime(std::chrono::nanoseconds renderTime, stc::time_point now, bool fromGpu = false) {
            m_journal.record(renderTime, now, fromGpu);
        }
        std::chrono::nanoseconds predictedRenderTime() const {
            return m_journal.predicted();
        }
        bool isStagingThirdFrame() const {
            return m_stagingThird;
        }

      private:
        bool                           canRender();
        void                           onFinishRender();
        bool                           newSchedulingEnabled();
        void                           executeFrame(bool jitDeferred);
        void                           onCompositeTimer();
        void                           cancelCompositeTimer();
        std::chrono::nanoseconds       baseSafetyMargin(std::chrono::nanoseconds interval) const;

        bool                           m_renderAtFrame       = true;
        bool                           m_pendingThird        = false;
        bool                           m_stagingThird        = false;
        bool                           m_compositeTimerArmed = false;
        bool                           m_hasTargetVBlank     = false;
        int                            m_tripleBufferFrames  = 0;
        stc::time_point                m_lastRenderBegun;
        stc::time_point                m_targetVBlank;
        std::chrono::nanoseconds       m_safetyMargin{2'000'000};
        CRenderJournal                 m_journal;

        PHLMONITORREF                  m_monitor;

        SP<EventLoop::CEventLoopTimer> m_compositeTimer;
        UP<Render::ISyncFDManager>     m_sync;

        WP<CMonitorFrameScheduler>     m_self;

        friend class CMonitor;
    };
}
