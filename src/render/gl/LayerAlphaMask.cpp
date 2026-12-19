#include "LayerAlphaMask.hpp"

#include "AsyncReadback.hpp"
#include "../../desktop/view/LayerSurface.hpp"
#include "../../protocols/LayerShell.hpp"
#include "../../protocols/core/Compositor.hpp"
#include "../OpenGL.hpp"

#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <unordered_map>
#include <vector>

namespace Render::GL::LayerAlphaMask {

    namespace {
        constexpr int         POOL_STEP          = 8; // 8x8 per pass -> 2 passes = 64x64 tiles
        constexpr int         MIN_SURFACE_PIXELS = 256 * 128;
        constexpr int         STABLE_FRAMES_REQ  = 2;
        constexpr size_t      MAX_TRACKED_LAYERS = 32;

        constexpr const char* POOL_VERT_SRC = R"(#version 300 es
layout(location = 0) in vec2 pos;
layout(location = 1) in vec2 texcoord;
out vec2 v_texcoord;
void main() {
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
    v_texcoord = texcoord;
}
)";

#define LAYER_POOL_FRAG_BODY                                                                                                                                                       \
    R"(precision highp float;
uniform vec2 invSrcSize;
uniform vec2 outSize;
in vec2 v_texcoord;
out vec4 fragColor;
void main() {
    vec2 base = floor(v_texcoord * outSize) * 8.0;
    float m = 0.0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            vec2 uv = (base + vec2(float(x) * 2.0 + 1.0, float(y) * 2.0 + 1.0)) * invSrcSize;
            m = max(m, texture(tex, clamp(uv, vec2(0.0), vec2(1.0))).a);
        }
    }
    fragColor = vec4(0.0, 0.0, 0.0, m > 0.0002 ? 1.0 : 0.0);
}
)"

        constexpr const char* POOL_FRAG_2D_SRC  = "#version 300 es\nuniform sampler2D tex;\n" LAYER_POOL_FRAG_BODY;
        constexpr const char* POOL_FRAG_EXT_SRC = "#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\nuniform samplerExternalOES tex;\n" LAYER_POOL_FRAG_BODY;

#undef LAYER_POOL_FRAG_BODY

        struct SPoolProgram {
            GLuint prog       = 0;
            GLint  uTex       = -1;
            GLint  uInvSrc    = -1;
            GLint  uOutSize   = -1;
            bool   initFailed = false;
        };

        SPoolProgram g_prog2D;
        SPoolProgram g_progExt;
        GLuint       g_linearSampler = 0;

        struct SLayerProbeEntry {
            PHLLSREF          layer;
            uint64_t          commitRevision = 0;
            uint32_t          texID          = 0;
            Vector2D          bufSize        = {};
            int               stableFrames   = 0;

            SAsyncReadbackJob job;
            int               gridW    = 0;
            int               gridH    = 0;
            int               srcW     = 0;
            int               srcH     = 0;
            uint64_t          jobRev   = 0;
            uint32_t          jobTexID = 0;

            bool              probed = false;
            STileMaskResult   result;
        };

        std::unordered_map<uintptr_t, SLayerProbeEntry> g_entries;

        bool                                            ensureProgram(SPoolProgram& p, const char* fragSrc) {
            if (p.prog != 0)
                return true;
            if (p.initFailed)
                return false;

            const GLuint prog = linkProbeProgram(POOL_VERT_SRC, fragSrc);
            if (!prog) {
                p.initFailed = true;
                return false;
            }

            p.prog     = prog;
            p.uTex     = glGetUniformLocation(prog, "tex");
            p.uInvSrc  = glGetUniformLocation(prog, "invSrcSize");
            p.uOutSize = glGetUniformLocation(prog, "outSize");
            return true;
        }

        void releaseJobGL(SLayerProbeEntry& entry) {
            entry.job.release();
            entry.gridW = 0;
            entry.gridH = 0;
        }

        void pruneStaleEntries() {
            pruneExpiredProbeEntries(g_entries, [](const auto& e) { return e.layer.expired(); }, releaseJobGL);
        }

        bool isEligible(const PHLLS& layer, const SP<Render::ITexture>& tex) {
            if (!layer || !tex || !tex->ok() || tex->m_opaque)
                return false;
            if (layer->m_layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND)
                return false;
            if (tex->m_type != Render::TEXTURE_RGBA && tex->m_type != Render::TEXTURE_EXTERNAL)
                return false;
            const auto surf = layer->wlSurface() ? layer->wlSurface()->resource() : nullptr;
            if (!surf || surf->m_current.transform != WL_OUTPUT_TRANSFORM_NORMAL || surf->m_current.viewport.hasSource)
                return false;
            const int w = sc<int>(tex->m_size.x);
            const int h = sc<int>(tex->m_size.y);
            if (w <= 0 || h <= 0 || sc<int64_t>(w) * sc<int64_t>(h) < MIN_SURFACE_PIXELS)
                return false;
            return true;
        }

        void harvest(SLayerProbeEntry& entry) {
            const auto status = entry.job.poll();
            if (status == SAsyncReadbackJob::ePollStatus::PENDING)
                return;
            if (status == SAsyncReadbackJob::ePollStatus::FAILED || entry.gridW <= 0 || entry.gridH <= 0) {
                releaseJobGL(entry);
                return;
            }

            STileMaskResult res;
            const bool      mappedOk =
                entry.job.mapAndRead([&](const uint8_t* mapped) { res = buildTileRegion(mapped, entry.gridW, entry.gridH, entry.srcW, entry.srcH, TILE_SIZE_PX); });

            const uint64_t jobRev   = entry.jobRev;
            const uint32_t jobTexID = entry.jobTexID;
            releaseJobGL(entry);

            if (mappedOk && jobRev == entry.commitRevision && jobTexID == entry.texID) {
                entry.result = std::move(res);
                entry.probed = true;
            }
        }

        void kickProbe(const SP<Render::ITexture>& tex, SLayerProbeEntry& entry) {
            auto& glBackend = Render::GL::gl();
            if (!glBackend || glBackend->m_eglContextVersion < CHyprOpenGLImpl::EGL_CONTEXT_GLES_3_0)
                return;

            const bool isExt = tex->m_type == Render::TEXTURE_EXTERNAL;
            if (isExt && !glBackend->m_exts.OES_EGL_image_external_essl3)
                return;

            SPoolProgram& pass1Prog = isExt ? g_progExt : g_prog2D;
            if (!ensureProgram(pass1Prog, isExt ? POOL_FRAG_EXT_SRC : POOL_FRAG_2D_SRC))
                return;
            if (!ensureProgram(g_prog2D, POOL_FRAG_2D_SRC))
                return;

            const auto dims = compute2PassPoolDims(sc<int>(tex->m_size.x), sc<int>(tex->m_size.y), POOL_STEP);
            if (!dims.valid())
                return;

            CProbeGLStateGuard stateGuard{glBackend};

            auto&              midRT  = sharedProbeMidRT();
            auto&              gridRT = sharedProbeGridRT();
            if (!midRT.ensure(dims.midW, dims.midH, GL_LINEAR) || !gridRT.ensure(dims.gridW, dims.gridH, GL_LINEAR))
                return;

            glBackend->blend(false);
            glBackend->setCapStatus(GL_SCISSOR_TEST, false);
            glBackend->setCapStatus(GL_STENCIL_TEST, false);
            glBackend->bindVertexArray(glBackend->sharedQuadVao());
            glBackend->setActiveTexture(GL_TEXTURE0);
            glBindSampler(0, ensureProbeSampler(g_linearSampler, GL_LINEAR));

            // Pass 1: src -> mid (8x8 exact bilinear max-pool)
            glBackend->bindFramebuffer(GL_FRAMEBUFFER, midRT.fb);
            glBackend->setViewport(0, 0, dims.midW, dims.midH);
            glBackend->useRawProgram(pass1Prog.prog);
            glUniform1i(pass1Prog.uTex, 0);
            glUniform2f(pass1Prog.uInvSrc, 1.0F / sc<float>(dims.srcW), 1.0F / sc<float>(dims.srcH));
            glUniform2f(pass1Prog.uOutSize, sc<float>(dims.midW), sc<float>(dims.midH));
            glBackend->bindTexture(isExt ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D, tex->m_texID);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

            // Pass 2: mid -> grid (64x64 exact bilinear max-pool)
            glBackend->bindFramebuffer(GL_FRAMEBUFFER, gridRT.fb);
            glBackend->setViewport(0, 0, dims.gridW, dims.gridH);
            if (isExt) {
                glBackend->useRawProgram(g_prog2D.prog);
                glUniform1i(g_prog2D.uTex, 0);
            }
            glUniform2f(g_prog2D.uInvSrc, 1.0F / sc<float>(dims.midW), 1.0F / sc<float>(dims.midH));
            glUniform2f(g_prog2D.uOutSize, sc<float>(dims.gridW), sc<float>(dims.gridH));
            glBackend->bindTexture(GL_TEXTURE_2D, midRT.tex);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

            // Async PBO readback of the tiny grid (e.g. 30x17 = 2,040 bytes).
            releaseJobGL(entry);
            if (!entry.job.enqueueRect(dims.gridW, dims.gridH, 1))
                return;

            entry.gridW    = dims.gridW;
            entry.gridH    = dims.gridH;
            entry.srcW     = dims.srcW;
            entry.srcH     = dims.srcH;
            entry.jobRev   = entry.commitRevision;
            entry.jobTexID = entry.texID;
        }
    }

    STileMaskResult buildTileRegion(const uint8_t* rgba, int gridW, int gridH, int srcW, int srcH, int tileSize) {
        STileMaskResult out;
        if (!rgba || gridW <= 0 || gridH <= 0 || srcW <= 0 || srcH <= 0 || tileSize <= 0)
            return out;

        out.valid = true;

        std::vector<pixman_box32_t> rects;
        rects.reserve(sc<size_t>(gridW) * sc<size_t>(gridH) / 4 + 4);

        int64_t coveredArea = 0;
        for (int gy = 0; gy < gridH; ++gy) {
            const int y0 = gy * tileSize;
            if (y0 >= srcH)
                break;
            const int y1 = std::min(srcH, y0 + tileSize);

            int       gx = 0;
            while (gx < gridW) {
                const size_t idx = (sc<size_t>(gy) * sc<size_t>(gridW) + sc<size_t>(gx)) * 4;
                if (rgba[idx + 3] == 0) {
                    ++gx;
                    continue;
                }

                const int runStart = gx;
                while (gx < gridW && rgba[(sc<size_t>(gy) * sc<size_t>(gridW) + sc<size_t>(gx)) * 4 + 3] != 0)
                    ++gx;

                const int x0 = runStart * tileSize;
                if (x0 >= srcW)
                    break;
                const int x1 = std::min(srcW, gx * tileSize);
                if (x1 > x0) {
                    rects.push_back({.x1 = x0, .y1 = y0, .x2 = x1, .y2 = y1});
                    coveredArea += sc<int64_t>(x1 - x0) * sc<int64_t>(y1 - y0);
                }
            }
        }

        if (rects.empty()) {
            out.empty = true;
            return out;
        }

        const int64_t totalArea = sc<int64_t>(srcW) * sc<int64_t>(srcH);
        if (sc<double>(coveredArea) >= sc<double>(totalArea) * sc<double>(MAX_KEEP_AREA_RATIO)) {
            out.fullCoverage = true;
            return out;
        }

        pixman_region32_t pix = {};
        if (pixman_region32_init_rects(&pix, rects.data(), sc<int>(rects.size()))) {
            out.nonEmptyBufRect = CRegion{&pix};
            pixman_region32_fini(&pix);
        } else {
            out.fullCoverage = true;
        }

        return out;
    }

    void update(const PHLLS& layer, const SP<Render::ITexture>& tex) {
        if (!isEligible(layer, tex)) {
            if (layer)
                eraseProbeEntry(g_entries, rc<uintptr_t>(layer.get()), releaseJobGL);
            return;
        }

        pruneStaleEntries();
        const uintptr_t key = rc<uintptr_t>(layer.get());
        auto            it  = g_entries.find(key);
        if (it == g_entries.end()) {
            if (g_entries.size() >= MAX_TRACKED_LAYERS)
                return;
            it = g_entries.emplace(key, SLayerProbeEntry{.layer = layer}).first;
        }

        auto& entry = it->second;
        if (entry.layer.expired())
            entry.layer = layer;

        if (entry.commitRevision != layer->m_commitRevision || entry.texID != tex->m_texID || entry.bufSize != tex->m_size) {
            releaseJobGL(entry);
            entry.commitRevision = layer->m_commitRevision;
            entry.texID          = tex->m_texID;
            entry.bufSize        = tex->m_size;
            entry.stableFrames   = 0;
            entry.probed         = false;
            entry.result         = {};
            return;
        }

        if (entry.job.active()) {
            harvest(entry);
            return;
        }

        if (entry.probed)
            return;

        ++entry.stableFrames;
        if (entry.stableFrames < STABLE_FRAMES_REQ)
            return;

        kickProbe(tex, entry);
    }

    std::optional<CRegion> nonEmptyRegion(const PHLLS& layer, const SP<Render::ITexture>& tex, const SP<CWLSurfaceResource>& surface, const CBox& windowBox) {
        if (!layer || !tex || !surface || tex->m_opaque || windowBox.width <= 0.0 || windowBox.height <= 0.0)
            return std::nullopt;
        if (surface->m_current.transform != WL_OUTPUT_TRANSFORM_NORMAL || surface->m_current.viewport.hasSource)
            return std::nullopt;

        const auto it = g_entries.find(rc<uintptr_t>(layer.get()));
        if (it == g_entries.end())
            return std::nullopt;

        const auto& entry = it->second;
        if (entry.layer.expired() || entry.layer.lock() != layer)
            return std::nullopt;
        if (!entry.probed || !entry.result.valid || entry.result.fullCoverage)
            return std::nullopt;
        if (entry.commitRevision != layer->m_commitRevision || entry.texID != tex->m_texID || entry.bufSize != tex->m_size)
            return std::nullopt;
        if (entry.bufSize.x <= 0.0 || entry.bufSize.y <= 0.0)
            return std::nullopt;

        if (entry.result.empty)
            return CRegion{};

        CRegion mapped = entry.result.nonEmptyBufRect.copy();
        mapped.scale({windowBox.width / entry.bufSize.x, windowBox.height / entry.bufSize.y});
        mapped.translate(windowBox.pos());
        mapped.expand(2.0);
        mapped.intersect(windowBox);
        return mapped;
    }

    void cleanup() {
        for (auto& [_, entry] : g_entries)
            releaseJobGL(entry);
        g_entries.clear();

        releaseSharedProbeRTs();

        if (g_prog2D.prog) {
            glDeleteProgram(g_prog2D.prog);
            g_prog2D = {};
        }
        if (g_progExt.prog) {
            glDeleteProgram(g_progExt.prog);
            g_progExt = {};
        }
        if (g_linearSampler) {
            glDeleteSamplers(1, &g_linearSampler);
            g_linearSampler = 0;
        }
    }

}
