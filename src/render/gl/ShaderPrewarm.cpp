#include "ShaderPrewarm.hpp"

#include "../OpenGL.hpp"
#include "../../config/ConfigValue.hpp"
#include "../../debug/log/Logger.hpp"
#include "../../managers/eventLoop/EventLoopManager.hpp"
#include "../../managers/eventLoop/EventLoopTimer.hpp"

#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <chrono>

using namespace Render;
using namespace Render::GL;

namespace {
    using PFNGLMAXSHADERCOMPILERTHREADSKHRPROC = void (*)(GLuint);

    constexpr auto INITIAL_DELAY = std::chrono::milliseconds(450);
    constexpr auto STEP_INTERVAL = std::chrono::milliseconds(60);
}

CShaderPrewarmer::~CShaderPrewarmer() {
    shutdown();
}

void CShaderPrewarmer::init(std::string_view extensions) {
    if (extensions.find("GL_KHR_parallel_shader_compile") == std::string_view::npos)
        return;

    auto fn = rc<PFNGLMAXSHADERCOMPILERTHREADSKHRPROC>(eglGetProcAddress("glMaxShaderCompilerThreadsKHR"));
    if (!fn)
        return;

    // 0xFFFFFFFF asks the driver (e.g. Mesa iris) to use its default background worker pool.
    fn(0xFFFFFFFFu);
    m_parallel = true;
    LOG(Log::DEBUG, "GL_KHR_parallel_shader_compile enabled");
}

void CShaderPrewarmer::buildQueue() {
    m_queue.clear();
    m_nextIndex = 0;

    static auto PLIQUID = CConfigValue<Config::INTEGER>("decoration:lerp_liquid:enabled");
    const bool  liquid  = *PLIQUID != 0;

    const auto  push = [&](ePreparedFragmentShader frag, ShaderFeatureFlags features = 0) { m_queue.push_back({.frag = frag, .variant = SShaderVariant{.features = features}}); };

    push(SH_FRAG_BLUR1);
    push(SH_FRAG_BLUR2);
    push(SH_FRAG_BLURFINISH);

    if (liquid) {
        push(SH_FRAG_LIQUIDMASK);
        push(SH_FRAG_LIQUIDJFA);
        push(SH_FRAG_LIQUIDSDF);
        push(SH_FRAG_LIQUIDSMOOTH);
        push(SH_FRAG_SURFACE, SH_FEAT_RGBA | SH_FEAT_BLUR | SH_FEAT_LIQUID_FINISH);
        push(SH_FRAG_SURFACE, SH_FEAT_RGBA | SH_FEAT_BLUR | SH_FEAT_LIQUID_FINISH | SH_FEAT_DISCARD);
    }

    push(SH_FRAG_SURFACE, SH_FEAT_RGBA | SH_FEAT_GENIE_BLUR);
    push(SH_FRAG_SURFACE, SH_FEAT_RGBA | SH_FEAT_ROUNDING);
    push(SH_FRAG_SURFACE, SH_FEAT_ROUNDING);
    push(SH_FRAG_SURFACE, SH_FEAT_RGBA | SH_FEAT_ROUNDING | SH_FEAT_DOWNSCALE_AA);
}

void CShaderPrewarmer::schedule(CHyprOpenGLImpl& impl) {
    if (!g_pEventLoopManager)
        return;

    buildQueue();
    if (m_queue.empty())
        return;

    if (!m_timer) {
        m_timer = makeShared<CEventLoopTimer>(std::nullopt, [this, &impl](SP<CEventLoopTimer>, void*) { step(impl); }, nullptr);
        g_pEventLoopManager->addTimer(m_timer);
    }

    m_timer->updateTimeout(INITIAL_DELAY);
}

void CShaderPrewarmer::step(CHyprOpenGLImpl& impl) {
    if (!impl.m_shadersInitialized || !impl.m_shaders) {
        m_nextIndex = m_queue.size();
        return;
    }

    // Skip entries that were already compiled on demand and compile at most one new variant per tick.
    while (m_nextIndex < m_queue.size()) {
        const auto& entry = m_queue[m_nextIndex++];
        if (impl.hasShaderVariant(entry.frag, entry.variant))
            continue;

        impl.makeEGLCurrent();
        impl.getShaderVariant(entry.frag, entry.variant);
        break;
    }

    if (m_timer && m_nextIndex < m_queue.size())
        m_timer->updateTimeout(STEP_INTERVAL);
}

void CShaderPrewarmer::shutdown() {
    if (m_timer && g_pEventLoopManager)
        g_pEventLoopManager->removeTimer(m_timer);
    m_timer.reset();
    m_queue.clear();
    m_nextIndex = 0;
}
