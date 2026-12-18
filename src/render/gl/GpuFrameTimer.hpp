#pragma once

#include "../../defines.hpp"
#include "../../helpers/memory/Memory.hpp"

#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <string_view>

namespace Render::GL {
    // Non-blocking per-monitor GPU+CPU frame duration tracker using GL_EXT_disjoint_timer_query.
    class CGpuFrameTimer {
      public:
        void init(std::string_view extensions);
        void beginFrame(PHLMONITOR pMonitor);
        void endFrame(PHLMONITOR pMonitor);
        void destroyMonitor(PHLMONITORREF pMonitor);

        bool supported() const {
            return m_supported;
        }

      private:
        struct SQuerySlot {
            GLuint                                query      = 0;
            uint64_t                              gpuStartNs = 0;
            std::chrono::steady_clock::time_point cpuStart{};
            std::chrono::nanoseconds              cpuDuration{0};
            bool                                  pending  = false;
            bool                                  disjoint = false;
        };

        struct SMonitorState {
            std::array<SQuerySlot, 4>             ring{};
            size_t                                nextSlot    = 0;
            uint64_t                              activeStart = 0;
            std::chrono::steady_clock::time_point activeCpuStart{};
            bool                                  active = false;
        };

        bool                                   m_supported          = false;
        PFNGLQUERYCOUNTEREXTPROC               m_glQueryCounter     = nullptr;
        PFNGLGETQUERYOBJECTIVEXTPROC           m_glGetQueryObjectiv = nullptr;
        PFNGLGETQUERYOBJECTUI64VEXTPROC        m_glGetQueryObject64 = nullptr;
        std::map<PHLMONITORREF, SMonitorState> m_monitors;
    };
}
