#pragma once

#include "../../helpers/memory/Memory.hpp"
#include "../ShaderLoader.hpp"

#include <chrono>
#include <cstddef>
#include <string_view>
#include <vector>

class CShader;

namespace EventLoop {
    class CEventLoopTimer;
}

namespace Render::GL {
    class CHyprOpenGLImpl;

    // Enables parallel GLSL driver compilation (GL_KHR_parallel_shader_compile) and
    // prewarms hot Lerp shader variants asynchronously using GL_COMPLETION_STATUS_KHR
    // polling + program binary disk caching so startup and first animations never stall.
    class CShaderPrewarmer {
      public:
        ~CShaderPrewarmer();

        void        init(std::string_view extensions);
        void        schedule(CHyprOpenGLImpl& impl);
        void        shutdown();
        SP<CShader> takeInFlight(ePreparedFragmentShader frag, const SShaderVariant& variant);

      private:
        struct SEntry {
            ePreparedFragmentShader frag = SH_FRAG_SURFACE;
            SShaderVariant          variant;
        };

        struct SInFlight {
            ePreparedFragmentShader frag = SH_FRAG_SURFACE;
            SShaderVariant          variant;
            SP<CShader>             shader;
        };

        void                                  step(CHyprOpenGLImpl& impl);
        void                                  buildQueue();

        SP<EventLoop::CEventLoopTimer>        m_timer;
        std::vector<SEntry>                   m_queue;
        std::vector<SInFlight>                m_inFlight;
        size_t                                m_nextIndex   = 0;
        size_t                                m_cachedHits  = 0;
        size_t                                m_compiledCnt = 0;
        std::chrono::steady_clock::time_point m_startTime   = {};
        bool                                  m_parallel    = false;
    };
}
