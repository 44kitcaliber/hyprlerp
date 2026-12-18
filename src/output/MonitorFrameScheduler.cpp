#include "MonitorFrameScheduler.hpp"
#include "../config/ConfigValue.hpp"
#include "../Compositor.hpp"
#include "../render/Renderer.hpp"
#include "../eventLoop/EventLoopManager.hpp"
#include "../eventLoop/EventLoopTimer.hpp"
#include "OutputCommitCoordinator.hpp"
#include <algorithm>

using namespace Render::GL;
using namespace Monitor;

namespace {
    constexpr int                      TRIPLE_BUFFER_HYSTERESIS_FRAMES = 10;
    constexpr std::chrono::nanoseconds MIN_SAFETY_MARGIN{2'000'000};
    constexpr std::chrono::nanoseconds MAX_BASE_SAFETY_MARGIN{4'000'000};
    constexpr std::chrono::nanoseconds MARGIN_MISS_BUMP{1'000'000};
    constexpr std::chrono::nanoseconds MARGIN_HIT_DECAY{5'000};
    constexpr std::chrono::nanoseconds MIN_JIT_DELAY{500'000};
}

CMonitorFrameScheduler::CMonitorFrameScheduler(PHLMONITOR m) : m_monitor(m) {
    ;
}

CMonitorFrameScheduler::~CMonitorFrameScheduler() {
    if (m_compositeTimer) {
        m_compositeTimer->cancel();
        if (EventLoop::mgr())
            EventLoop::mgr()->removeTimer(m_compositeTimer);
        m_compositeTimer.reset();
    }
}

std::chrono::nanoseconds CMonitorFrameScheduler::baseSafetyMargin(std::chrono::nanoseconds interval) const {
    return std::clamp(interval / 4, MIN_SAFETY_MARGIN, MAX_BASE_SAFETY_MARGIN);
}

void CMonitorFrameScheduler::cancelCompositeTimer() {
    if (!m_compositeTimerArmed)
        return;

    m_compositeTimerArmed = false;
    if (m_compositeTimer)
        m_compositeTimer->updateTimeout(std::nullopt);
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

    const auto EMA    = m_journal.ema();
    const bool MISSED = ELAPSED >= INTERVAL;
    const bool HEAVY  = EMA >= (INTERVAL * 85) / 100;

    if (MISSED || HEAVY)
        m_tripleBufferFrames = TRIPLE_BUFFER_HYSTERESIS_FRAMES;
    else if (m_tripleBufferFrames > 0 && ELAPSED < (INTERVAL * 65) / 100 && EMA < (INTERVAL * 70) / 100)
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

    cancelCompositeTimer();
    m_lastRenderBegun = stc::now();

    // get a ref to ourselves. renderMonitor can destroy this scheduler if it decides to perform a monitor reload
    auto self      = m_self;
    m_stagingThird = true;

    Render::renderer()->renderMonitor(PMONITOR, false);

    if (!self)
        return;

    m_stagingThird = false;

    if (PMONITOR->m_commitCoordinator->hasStagedRender()) {
        m_pendingThird  = true;
        m_renderAtFrame = false;
        onFinishRender();
    } else {
        m_pendingThird  = false;
        m_renderAtFrame = true;
    }
}

void CMonitorFrameScheduler::onPresented(stc::time_point presentTime) {
    const auto PMONITOR = m_monitor.lock();
    if (!PMONITOR || !newSchedulingEnabled())
        return;

    if (m_hasTargetVBlank && !m_pendingThird) {
        const auto INTERVAL = PMONITOR->refreshInterval();
        const auto BASE_MAR = baseSafetyMargin(INTERVAL);
        if (presentTime > m_targetVBlank + INTERVAL / 2) {
            m_safetyMargin = std::min(std::max(m_safetyMargin, BASE_MAR) + MARGIN_MISS_BUMP, (INTERVAL * 60) / 100);
            LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> missed target vblank, safetyMargin={:.2f}ms", PMONITOR->m_name, m_safetyMargin.count() / 1e6);
        } else {
            m_safetyMargin = std::max(BASE_MAR, m_safetyMargin - MARGIN_HIT_DECAY);
        }
        m_hasTargetVBlank = false;
    }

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

        if (ml->m_damage.hasChanged() || ml->m_output->needsFrame || (self && self->m_tripleBufferFrames > 0))
            ml->scheduleFrame();
    });
}

void CMonitorFrameScheduler::executeFrame(bool jitDeferred) {
    const auto PMONITOR = m_monitor.lock();
    if (!PMONITOR)
        return;

    LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> executing frame (jit={}).", PMONITOR->m_name, jitDeferred);

    m_lastRenderBegun = stc::now();

    // get a ref to ourselves. renderMonitor can destroy this scheduler if it decides to perform a monitor reload
    // FIXME: this is horrible. "renderMonitor" should not be able to do that.
    auto self = m_self;

    PMONITOR->m_deferFrameCallbacks = jitDeferred;
    Render::renderer()->renderMonitor(PMONITOR);
    PMONITOR->m_deferFrameCallbacks = false;

    if (!PMONITOR->m_output || (!PMONITOR->m_output->pendingPageFlip() && !PMONITOR->m_commitCoordinator->hasPendingCommit()))
        PMONITOR->flushDeferredFrameCallbacks(Time::steadyNow());

    if (!self)
        return;

    if (!PMONITOR->m_directScanoutIsActive)
        onFinishRender();
}

void CMonitorFrameScheduler::onCompositeTimer() {
    m_compositeTimerArmed = false;

    const auto PMONITOR = m_monitor.lock();
    if (!PMONITOR || !canRender())
        return;

    if (!newSchedulingEnabled()) {
        PMONITOR->m_lastPresentationTimer.reset();
        Render::renderer()->renderMonitor(PMONITOR);
        return;
    }

    if (!m_renderAtFrame)
        return;

    executeFrame(true);
}

void CMonitorFrameScheduler::onFrame() {
    const auto PMONITOR = m_monitor.lock();
    if (!PMONITOR || !canRender())
        return;

    PMONITOR->recheckSolitary();

    PMONITOR->m_tearingState.busy = false;

    if (PMONITOR->m_tearingState.activelyTearing && PMONITOR->m_solitaryClient.lock() /* can be invalidated by a recheck */) {
        cancelCompositeTimer();

        if (!PMONITOR->m_tearingState.frameScheduledWhileBusy)
            return; // we did not schedule a frame yet to be displayed, but we are tearing. Why render?

        PMONITOR->m_tearingState.nextRenderTorn          = true;
        PMONITOR->m_tearingState.frameScheduledWhileBusy = false;
    }

    if (!newSchedulingEnabled()) {
        cancelCompositeTimer();
        PMONITOR->m_lastPresentationTimer.reset();

        Render::renderer()->renderMonitor(PMONITOR);
        return;
    }

    if (!m_renderAtFrame) {
        LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> frame event, but m_renderAtFrame = false.", PMONITOR->m_name);
        return;
    }

    // Already waiting on the JIT composite deadline for this vblank; let intermediate
    // client commits and input accumulate until the timer fires.
    if (m_compositeTimerArmed)
        return;

    const auto NOW      = stc::now();
    const auto INTERVAL = PMONITOR->refreshInterval();
    const auto BASE_MAR = baseSafetyMargin(INTERVAL);
    if (m_safetyMargin < BASE_MAR)
        m_safetyMargin = BASE_MAR;

    // Just-in-time vblank-delayed compositing during continuous fixed-rate VSync:
    // skip delay after idle (zero first-frame wake latency), during VRR/tearing/mirrors,
    // or while dynamic triple buffering is active.
    // Note: DRM vblank timestamps refer to the start of active scanout (end of vblank),
    // which can be ~0.5-1.5ms ahead of NOW when the vblank IRQ fires.
    const bool FIXED_VSYNC   = !PMONITOR->m_vrrActive && !PMONITOR->m_tearingState.activelyTearing && !PMONITOR->isMirror() && m_tripleBufferFrames == 0 && !m_pendingThird;
    const auto SINCE_PRESENT = NOW - PMONITOR->m_lastPresentTime;
    const bool FRESH_PRESENT = PMONITOR->m_hasPresentTime && SINCE_PRESENT > -(INTERVAL / 2) && SINCE_PRESENT < INTERVAL;
    const bool CAN_JIT       = FIXED_VSYNC && FRESH_PRESENT;

    if (CAN_JIT) {
        auto nextVBlank = PMONITOR->m_lastPresentTime + INTERVAL;
        if (const auto aqVBlank = PMONITOR->m_output ? PMONITOR->m_output->nextVBlank() : std::nullopt;
            aqVBlank.has_value() && *aqVBlank > PMONITOR->m_lastPresentTime + INTERVAL / 2 && (*aqVBlank - NOW) <= INTERVAL + std::chrono::milliseconds(2))
            nextVBlank = *aqVBlank;

        const auto PREDICTED = m_journal.hasSamples() ? predictedRenderTime() : std::min(INTERVAL / 2, std::chrono::nanoseconds(4'000'000));
        const auto LEAD      = PREDICTED + m_safetyMargin;
        const auto MAX_LEAD  = (INTERVAL * 85) / 100;

        if (LEAD < MAX_LEAD) {
            const auto WAKE_AT = nextVBlank - LEAD;
            const auto DELAY   = WAKE_AT - NOW;
            if (DELAY > MIN_JIT_DELAY) {
                if (!m_compositeTimer && EventLoop::mgr()) {
                    m_compositeTimer = makeShared<EventLoop::CEventLoopTimer>(
                        std::nullopt, [](SP<EventLoop::CEventLoopTimer>, void* data) { sc<CMonitorFrameScheduler*>(data)->onCompositeTimer(); }, this);
                    EventLoop::mgr()->addTimer(m_compositeTimer);
                }
                if (m_compositeTimer) {
                    m_compositeTimerArmed = true;
                    m_targetVBlank        = nextVBlank;
                    m_hasTargetVBlank     = true;
                    m_compositeTimer->updateTimeout(DELAY);
                    LOG(Log::TRACE, "CMonitorFrameScheduler: {} -> JIT defer {:.2f}ms (pred={:.2f}ms, margin={:.2f}ms)", PMONITOR->m_name, DELAY.count() / 1e6,
                        PREDICTED.count() / 1e6, m_safetyMargin.count() / 1e6);
                    return;
                }
            }
        }
    }

    m_targetVBlank    = PMONITOR->m_hasPresentTime ? PMONITOR->predictNextPresentTime(NOW) : (NOW + INTERVAL);
    m_hasTargetVBlank = PMONITOR->m_hasPresentTime && FIXED_VSYNC;
    executeFrame(false);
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
