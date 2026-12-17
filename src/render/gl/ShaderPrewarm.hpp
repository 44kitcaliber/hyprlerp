#pragma once

#include "../../helpers/memory/Memory.hpp"
#include "../ShaderLoader.hpp"

#include <cstddef>
#include <string_view>
#include <vector>

namespace EventLoop {
    class CEventLoopTimer;
}

namespace Render::GL {
    class CHyprOpenGLImpl;

    // Enables parallel GLSL driver compilation (GL_KHR_parallel_shader_compile) and
    // prewarms hot Lerp shader variants one per idle tick after startup so the first
    // Spotlight, Notification, Wallpaper, or Genie frame never stalls on GLSL compile.
    class CShaderPrewarmer {
      public:
        ~CShaderPrewarmer();

        void init(std::string_view extensions);
        void schedule(CHyprOpenGLImpl& impl);
        void shutdown();

      private:
        struct SEntry {
            ePreparedFragmentShader frag = SH_FRAG_SURFACE;
            SShaderVariant          variant;
        };

        void                           step(CHyprOpenGLImpl& impl);
        void                           buildQueue();

        SP<EventLoop::CEventLoopTimer> m_timer;
        std::vector<SEntry>            m_queue;
        size_t                         m_nextIndex = 0;
        bool                           m_parallel  = false;
    };
}
