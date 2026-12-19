#include "GpuFrameTimer.hpp"

#include "../../debug/log/Logger.hpp"
#include "../../output/Monitor.hpp"
#include "../../output/MonitorFrameScheduler.hpp"

#include <EGL/egl.h>
#include <algorithm>

using namespace Render::GL;

void CGpuFrameTimer::init(std::string_view extensions) {
    if (!extensions.contains("GL_EXT_disjoint_timer_query"))
        return;

    m_glQueryCounter     = rc<PFNGLQUERYCOUNTEREXTPROC>(eglGetProcAddress("glQueryCounterEXT"));
    m_glGetQueryObjectiv = rc<PFNGLGETQUERYOBJECTIVEXTPROC>(eglGetProcAddress("glGetQueryObjectivEXT"));
    m_glGetQueryObject64 = rc<PFNGLGETQUERYOBJECTUI64VEXTPROC>(eglGetProcAddress("glGetQueryObjectui64vEXT"));

    if (m_glQueryCounter && m_glGetQueryObjectiv && m_glGetQueryObject64) {
        GLint disjoint = 0;
        glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
        m_supported = true;
        LOG(Log::DEBUG, "GL_EXT_disjoint_timer_query enabled for non-blocking GPU frame timing");
    }
}

void CGpuFrameTimer::beginFrame(PHLMONITOR pMonitor) {
    if (!m_supported || !pMonitor)
        return;

    const bool usesFence = pMonitor->m_frameScheduler && pMonitor->m_frameScheduler->usesFenceTiming();
    auto       it        = m_monitors.find(pMonitor);
    if (usesFence) {
        if (it != m_monitors.end()) {
            it->second.active = false;
            for (auto& slot : it->second.ring) {
                slot.pending  = false;
                slot.disjoint = false;
            }
        }
        return;
    }

    auto& state    = it != m_monitors.end() ? it->second : m_monitors[pMonitor];
    GLint disjoint = 0;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    if (disjoint != 0) {
        for (auto& [mon, monState] : m_monitors) {
            for (auto& slot : monState.ring) {
                if (slot.pending)
                    slot.disjoint = true;
            }
        }
    }

    if (pMonitor->m_frameScheduler) {
        const auto NOW = std::chrono::steady_clock::now();
        for (auto& slot : state.ring) {
            if (!slot.pending || slot.query == 0)
                continue;
            GLint avail = 0;
            m_glGetQueryObjectiv(slot.query, GL_QUERY_RESULT_AVAILABLE_EXT, &avail);
            if (!avail)
                continue;
            GLuint64 gpuEndNs = 0;
            m_glGetQueryObject64(slot.query, GL_QUERY_RESULT, &gpuEndNs);
            const bool isDisjoint = slot.disjoint;
            slot.pending          = false;
            slot.disjoint         = false;
            if (!isDisjoint && gpuEndNs >= slot.gpuStartNs) {
                const auto gpuDur = std::chrono::nanoseconds(static_cast<int64_t>(gpuEndNs - slot.gpuStartNs));
                pMonitor->m_frameScheduler->recordRenderTime(std::max(gpuDur, slot.cpuDuration), NOW, true);
            }
        }
    }

    GLint64 startNs = 0;
    glGetInteger64v(GL_TIMESTAMP_EXT, &startNs);
    state.activeStart    = static_cast<uint64_t>(startNs);
    state.activeCpuStart = std::chrono::steady_clock::now();
    state.active         = true;
}

void CGpuFrameTimer::endFrame(PHLMONITOR pMonitor) {
    if (!m_supported || !pMonitor)
        return;

    auto it = m_monitors.find(pMonitor);
    if (it == m_monitors.end() || !it->second.active)
        return;

    auto& state  = it->second;
    state.active = false;

    auto& slot = state.ring[state.nextSlot];
    if (slot.pending)
        return;

    if (slot.query == 0)
        glGenQueries(1, &slot.query);
    if (slot.query == 0)
        return;

    m_glQueryCounter(slot.query, GL_TIMESTAMP_EXT);
    slot.gpuStartNs  = state.activeStart;
    slot.cpuStart    = state.activeCpuStart;
    slot.cpuDuration = std::chrono::steady_clock::now() - state.activeCpuStart;
    slot.pending     = true;
    slot.disjoint    = false;
    state.nextSlot   = (state.nextSlot + 1) % state.ring.size();
}

void CGpuFrameTimer::destroyMonitor(PHLMONITORREF pMonitor) {
    auto it = m_monitors.find(pMonitor);
    if (it == m_monitors.end())
        return;
    for (auto& slot : it->second.ring) {
        if (slot.query != 0) {
            glDeleteQueries(1, &slot.query);
            slot.query = 0;
        }
    }
    m_monitors.erase(it);
}
