#pragma once

#include "../../defines.hpp"
#include "../Texture.hpp"
#include "GLFramebuffer.hpp"

#include <GLES3/gl32.h>
#include <cstdint>
#include <unordered_map>

namespace Render {
    class CRenderContext;
}

namespace Render::GL {
    class CHyprOpenGLImpl;

    // Lazy half-resolution hardware-mipmapped texture cache (Mutter MetaTextureMipmap style)
    // for heavily downscaled (<0.53x) SDR surfaces. Automatically evicts destroyed or idle entries.
    class CHalfResMipCache {
      public:
        SP<ITexture> get(CHyprOpenGLImpl& gl, CRenderContext& ctx, const SP<ITexture>& tex);
        void         evict(GLuint texID);
        void         tickFrame();
        void         clear();

      private:
        struct SEntry {
            SP<CGLFramebuffer> fb;
            Vector2D           srcSize       = {};
            uint64_t           generation    = 0;
            uint64_t           lastUsedFrame = 0;
        };

        std::unordered_map<GLuint, SEntry> m_entries;
        uint64_t                           m_frame = 0;
    };
}
