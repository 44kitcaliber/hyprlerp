#include "MonitorFrameScheduler.hpp"
#include "../config/ConfigValue.hpp"
#include "../Compositor.hpp"
#include "../render/Renderer.hpp"
#include "../eventLoop/EventLoopManager.hpp"
#include "OutputCommitCoordinator.hpp"

using namespace Render::GL;
using namespace Monitor;

namespace {
    constexpr int TRIPLE_BUFFER_HYSTERESIS_FRAMES = 10;
}

CMonitorFrameScheduler::CMonitorFrameScheduler(PHLMONITOR m) : m_monitor(m) {
    ;
}

bool CMonitorFrameScheduler::newSchedulingEnabled() {
    static auto PENABLENEW = CConfigValue<Config::BOOL>("render:new_render_scheduling");

    return *PENABLENEW && Render::renderer()->explicitSyncSupported() && m_monitor && !m_monitor->m_directScanoutIsActive && (!m_monitor->m_commitCoordinator->asyncEnabled());
}

void CMonitorFrameScheduler::onSyncFired() {
    const auto PMONITOR = m_monitor.lock();
    if (!PMONITOR || !newSchedulingEnabled())
        return;

    const auto NOW      = stc::now();
    const auto ELAPSED  = NOW - m_lastRenderBegun;
    const auto INTERVAL = PMONITOR->refreshInterval();

    if (!m_journal.hasGpuTiming())
        m_journal.record(ELAPSED, NOW, false);

    const auto PREDICTED = predictedRenderTime();
    const bool MISSED    = ELAPSED >= INTERVAL;
    const bool HEAVY     = PREDICTED >= (INTERVAL * 85) / 100;

    if (MISSED || HEAVY)
        m_tripleBufferFrames = TRIPLE_BUFFER_HYSTERESIS_FRAMES;
    else if (m_tripleBufferFrames > 0 && ELAPSED < (INTERVAL * 65) / 100 && PREDICTED < (INTERVAL * 70) / 100)
        --m_tripleBufferFrames;

    if (m_pendingThird)
        return;

    if (!MISSED && m_tripleBufferFrames == 0) {
        LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> onSyncFired, didn't miss.", PMONITOR->m_name);
        m_renderAtFrame = true;
        return;
    }

    // Only pre-render a third frame when the monitor actually has pending work; otherwise
    // keep frame-event scheduling active so we never stall waiting on a nonexistent present.
    if (!PMONITOR->m_damage.hasChanged() && !PMONITOR->m_output->needsFrame && PMONITOR->m_forceFullFrames == 0) {
        m_renderAtFrame = true;
        return;
    }

    LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> onSyncFired, overlapping frame (missed={}, hysteresis={}).", PMONITOR->m_name, MISSED, m_tripleBufferFrames);

    m_lastRenderBegun = stc::now();

    // get a ref to ourselves. renderMonitor can destroy this scheduler if it decides to perform a monitor reload
    auto self = m_self;

    Render::renderer()->renderMonitor(PMONITOR, false);

    if (!self)
        return;

    if (PMONITOR->m_commitCoordinator->hasStagedRender()) {
        m_pendingThird  = true;
        m_renderAtFrame = false;
        onFinishRender();
    } else {
        m_pendingThird  = false;
        m_renderAtFrame = true;
    }
}

void CMonitorFrameScheduler::onPresented() {
    const auto PMONITOR = m_monitor.lock();
    if (!PMONITOR || !newSchedulingEnabled())
        return;

    if (!m_pendingThird) {
        m_renderAtFrame = true;
        return;
    }

    LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> onPresented, committing staged frame.", PMONITOR->m_name);

    m_pendingThird = false;

    EventLoop::mgr()->doLater([m = PHLMONITORREF{PMONITOR}, self = m_self] {
        if (!m || !m->m_output)
            return;

        auto ml = m.lock();

        Render::renderer()->commitPendingAndDoExplicitSync(ml);

        if (self)
            self->m_renderAtFrame = true;

        if (ml->m_damage.hasChanged())
            ml->scheduleFrame();
    });
}

void CMonitorFrameScheduler::onFrame() {
    const auto PMONITOR = m_monitor.lock();
    if (!PMONITOR || !canRender())
        return;

    PMONITOR->recheckSolitary();

    PMONITOR->m_tearingState.busy = false;

    if (PMONITOR->m_tearingState.activelyTearing && PMONITOR->m_solitaryClient.lock() /* can be invalidated by a recheck */) {

        if (!PMONITOR->m_tearingState.frameScheduledWhileBusy)
            return; // we did not schedule a frame yet to be displayed, but we are tearing. Why render?

        PMONITOR->m_tearingState.nextRenderTorn          = true;
        PMONITOR->m_tearingState.frameScheduledWhileBusy = false;
    }

    if (!newSchedulingEnabled()) {
        PMONITOR->m_lastPresentationTimer.reset();

        Render::renderer()->renderMonitor(PMONITOR);
        return;
    }

    if (!m_renderAtFrame) {
        LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> frame event, but m_renderAtFrame = false.", PMONITOR->m_name);
        return;
    }

    LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> frame event, render = true, rendering normally.", PMONITOR->m_name);

    m_lastRenderBegun = stc::now();

    // get a ref to ourselves. renderMonitor can destroy this scheduler if it decides to perform a monitor reload
    // FIXME: this is horrible. "renderMonitor" should not be able to do that.
    auto self = m_self;

    Render::renderer()->renderMonitor(PMONITOR);

    if (!self)
        return;

    onFinishRender();
}

void CMonitorFrameScheduler::onFinishRender() {
    const auto PMONITOR = m_monitor.lock();
    if (PMONITOR && PMONITOR->m_inFence.isValid()) {
        m_sync.reset();
        auto fd = PMONITOR->m_inFence.duplicate();
        if (fd.isValid()) {
            EventLoop::mgr()->doOnReadable(std::move(fd), [this, self = m_self] {
                if (!self)
                    return;
                onSyncFired();
            });
            return;
        }
    }

    m_sync = Render::renderer()->createSyncFDManager(); // this destroys the old sync
    if (!m_sync || !m_sync->isValid()) {
        LOG(Log::ERR, "CMonitorFrameScheduler: explicit sync failed, falling back to frame events");
        m_sync.reset();
        m_renderAtFrame = true;
        return;
    }

    EventLoop::mgr()->doOnReadable(m_sync->fd().duplicate(), [this, self = m_self] {
        if (!self) // might've gotten destroyed
            return;
        onSyncFired();
    });
}

bool CMonitorFrameScheduler::canRender() {
    if ((Core::compositor()->m_aqBackend->hasSession() && !Core::compositor()->m_aqBackend->session->active) || !Core::compositor()->m_sessionActive) {
        LOG(Log::WARN, "Attempted to render frame on inactive session!");
        return false; // cannot draw on session inactive (different tty)
    }

    if (!m_monitor->m_enabled)
        return false;

    if (!m_monitor->m_commitCoordinator->canBeginFrame())
        return false;

    return true;
}
