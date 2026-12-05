#include <includes.hpp>
#include <gtest/gtest.h>

#define private public
#include <desktop/view/window/Window.hpp>
#include <layout/algorithm/Algorithm.hpp>
#include <layout/algorithm/floating/default/DefaultFloatingAlgorithm.hpp>
#include <layout/space/Space.hpp>
#include <state/MonitorState.hpp>
#undef private

#include <Compositor.hpp>
#include <animation/AnimationManager.hpp>
#include <config/ConfigValue.hpp>
#include <config/lua/ConfigManager.hpp>
#include <config/shared/animation/AnimationTree.hpp>
#include <config/shared/inotify/ConfigWatcher.hpp>
#include <config/shared/workspace/WorkspaceRuleManager.hpp>
#include <desktop/state/WindowState.hpp>
#include <desktop/view/window/WindowBackend.hpp>
#include <event/EventBus.hpp>
#include <layout/LayoutManager.hpp>
#include <layout/algorithm/TiledAlgorithm.hpp>
#include <layout/target/WindowTarget.hpp>
#include <managers/eventLoop/EventLoopManager.hpp>
#include <output/Monitor.hpp>
#include <protocols/PresentationTime.hpp>
#include <protocols/XDGShell.hpp>
#include <protocols/core/Compositor.hpp>
#include <render/ElementRenderer.hpp>
#include <render/Renderer.hpp>
#include <render/decorations/DecorationPositioner.hpp>
#include <workspace/RegularWorkspace.hpp>

#include <vector>

using namespace Desktop::View;
using namespace Hyprutils::OS;
using namespace Layout;
using namespace Layout::Floating;
using namespace Render;

namespace {
    class CConstraintTestOutput : public Aquamarine::IOutput {
      public:
        bool commit() override {
            return false;
        }
        bool test() override {
            return false;
        }
        SP<Aquamarine::IBackendImplementation> getBackend() override {
            return nullptr;
        }
        std::vector<SDRMFormat> getRenderFormats() override {
            return {};
        }
        bool pendingPageFlip() override {
            return false;
        }
        bool pendingIdleFrame() override {
            return false;
        }
    };

    class CConstraintStubBackend : public IWindowBackend {
      public:
        bool valid() const override {
            return true;
        }
        bool isMapped() const override {
            return true;
        }
        eBackendType type() const override {
            return eBackendType::WINDOW_BACKEND_WAYLAND;
        }
        pid_t pid() const override {
            return 3000;
        }
        SP<CWLSurfaceResource> surface() const override {
            return nullptr;
        }
        PHLWINDOW parent() const override {
            return nullptr;
        }
        SBackendClientID clientID() const override {
            return {};
        }
        bool initialCommit() const override {
            return false;
        }
        bool clientDecorated() const override {
            return false;
        }
        bool hasPendingResize() const override {
            return false;
        }
        SClientGeometry geometry() const override {
            return {};
        }
        SGeometryHints geometryHints(eBackendState) const override {
            return m_hints;
        }
        SBackendMetadata metadata() const override {
            return {};
        }
        SBackendTraits traits() const override {
            return {};
        }
        double surfaceScale() const override {
            return 1.0;
        }
        Vector2D reportedSize() const override {
            return {400, 300};
        }
        CBox clientToLogical(const CBox& box, PHLMONITOR) const override {
            return box;
        }
        CBox logicalToClient(const CBox& box, PHLMONITOR) const override {
            return box;
        }
        Vector2D surfaceLocalToBuffer(const Vector2D& local) const override {
            return local;
        }
        Vector2D bufferToSurfaceLocal(const Vector2D& buffer) const override {
            return buffer;
        }
        void configure(const CBox&, PHLMONITOR, bool) override {}
        void acknowledgeConfigure(const CBox&) override {}
        void setActive(bool) override {}
        void setFullscreen(bool) override {}
        void setMaximized(bool) override {}
        void setTiled(bool) override {}
        void setResizing(bool) override {}
        bool setSuspended(bool) override {
            return false;
        }
        void           setMinimized(bool) override {}
        void           restackToTop() override {}
        void           close() override {}
        void           ping() override {}
        void           attach(PHLWINDOWREF) override {}

        SGeometryHints m_hints;
    };

    class CNullTiledAlgorithm : public ITiledAlgorithm {
      public:
        void        newTarget(SP<ITarget>) override {}
        void        movedTarget(SP<ITarget>, std::optional<Vector2D>) override {}
        void        removeTarget(SP<ITarget>) override {}
        void        resizeTarget(const Vector2D&, SP<ITarget>, eRectCorner) override {}
        void        recalculate(eRecalculateReason) override {}
        void        swapTargets(SP<ITarget>, SP<ITarget>) override {}
        void        moveTargetInDirection(SP<ITarget>, Math::eDirection, bool) override {}
        SP<ITarget> getNextCandidate(SP<ITarget>) override {
            return nullptr;
        }
    };

    class CNullElementRenderer : public IElementRenderer {
      private:
        void draw(CRenderContext&, WP<CBorderPassElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CClearPassElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CFramebufferElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CPreBlurElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CRectPassElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CShadowPassElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CInnerGlowPassElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CTexPassElement>, const CRegion&) override {}
        void draw(CRenderContext&, WP<CTextureMatteElement>, const CRegion&) override {}
    };

    class CNullRenderer : public IHyprRenderer {
      public:
        CNullRenderer() : m_elements(makeUnique<CNullElementRenderer>()) {}

        eType type() override {
            return RT_GL;
        }
        SRenderResult endRender(const std::function<void()>&) override {
            return {};
        }
        SP<ITexture> renderText(const std::string&, CHyprColor, int, bool, const std::string&, int, int) override {
            return nullptr;
        }
        UP<ISyncFDManager> createSyncFDManager() override {
            return nullptr;
        }
        WP<IElementRenderer> elementRenderer() override {
            return m_elements;
        }
        SP<ITexture> createStencilTexture(int, int) override {
            return nullptr;
        }
        SP<ITexture> createTexture(bool) override {
            return nullptr;
        }
        SP<ITexture> createTexture(uint32_t, uint8_t*, uint32_t, const Vector2D&, bool, bool) override {
            return nullptr;
        }
        SP<ITexture> createTexture(const Aquamarine::SDMABUFAttrs&, bool) override {
            return nullptr;
        }
        SP<ITexture> createTexture(int, int, unsigned char*) override {
            return nullptr;
        }
        SP<ITexture> createTexture(cairo_surface_t*) override {
            return nullptr;
        }
        SP<ITexture> createTexture(std::span<const float>, size_t) override {
            return nullptr;
        }
        bool explicitSyncSupported() override {
            return false;
        }
        bool fp16Supported() override {
            return false;
        }
        std::vector<SDRMFormat> getDRMFormats() override {
            return {};
        }
        std::vector<uint64_t> getDRMFormatModifiers(DRMFormat) override {
            return {};
        }
        SP<IFramebuffer> createFB(const std::string&) override {
            return nullptr;
        }
        void             disableScissor() override {}
        void             blend(bool) override {}
        void             drawShadow(CRenderContext&, const CBox&, int, float, const Render::SShadowFalloff&, const Config::CGradientValueData&, float, const SWindowRenderPresentation&) override {}
        void             drawShadow(CRenderContext&, const CBox&, int, float, const Render::SShadowFalloff&, const Config::CGradientValueData&, const Config::CGradientValueData&, float, float,
                                    const SWindowRenderPresentation&) override {}
        void             drawGlow(CRenderContext&, const CBox&, int, float, int, const Config::CGradientValueData&, float) override {}
        void             drawGlow(CRenderContext&, const CBox&, int, float, int, const Config::CGradientValueData&, const Config::CGradientValueData&, float, float) override {}
        void             setViewport(int, int, int, int) override {}
        SP<IFramebuffer> blurFramebuffer(CRenderContext&, SP<IFramebuffer>, float, const CRegion&, const SBlurContext&) override {
            return nullptr;
        }
        void refreshBlurProvider() override {}
        void expandBlurDamage(CRegion&, float) const override {}
        bool blurProviderIsAnimated(CRenderContext&) const override {
            return false;
        }
        bool blurProviderRequiresLiveBlur() const override {
            return false;
        }
        bool reloadShaders(const std::string&) override {
            return false;
        }
        void              renderOffToMain(CRenderContext&, SP<IFramebuffer>) override {}
        SP<IRenderbuffer> getOrCreateRenderbufferInternal(SP<Aquamarine::IBuffer>, uint32_t) override {
            return nullptr;
        }
        bool initRenderBuffer(CRenderContext&, SP<Aquamarine::IBuffer>, uint32_t) override {
            return false;
        }
        bool beginRenderInternal(CRenderContext&, PHLMONITOR, CRegion&, bool) override {
            return false;
        }
        bool beginFullFakeRenderInternal(CRenderContext&, PHLMONITOR, CRegion&, SP<IFramebuffer>, bool) override {
            return false;
        }

        UP<CNullElementRenderer> m_elements;
    };

    class FloatingConstraintsUnit : public ::testing::Test {
      protected:
        void SetUp() override {
            m_display.reset(wl_display_create());
            ASSERT_TRUE(m_display);

            m_previousCompositor     = std::move(g_pCompositor);
            m_previousEventLoop      = std::move(g_pEventLoopManager);
            m_previousRenderer       = std::move(g_pHyprRenderer);
            m_previousDecoPositioner = std::move(g_pDecorationPositioner);
            m_previousWindows        = std::move(Desktop::windowState());
            m_previousMonitorState   = std::move(State::monitorState());
            m_previousEventBus       = std::move(Event::bus());
            m_previousWatcher        = std::move(Config::watcher());
            m_previousConfig         = std::move(Config::mgr());
            m_previousAnimations     = std::move(Animation::mgr());
            m_previousTree           = std::move(Config::animationTree());
            m_previousWorkspaceRules = std::move(Config::workspaceRuleMgr());
            m_previousLayout         = std::move(g_layoutManager);
            m_previousPresentation   = std::move(PROTO::presentation);
            m_previousCoreCompositor = std::move(PROTO::compositor);
            m_previousXdgShell       = std::move(PROTO::xdgShell);
            m_installedGlobals       = true;

            Event::bus()                      = makeUnique<Event::CEventBus>();
            Desktop::windowState()            = makeUnique<Desktop::CWindowState>();
            State::monitorState()             = makeUnique<State::CMonitorStateTracker>();
            g_pCompositor                     = makeUnique<CCompositor>(true);
            g_pCompositor->m_wlDisplay        = m_display.get();
            g_pCompositor->m_wlEventLoop      = wl_display_get_event_loop(m_display.get());
            g_pCompositor->m_drm.fd           = -1;
            g_pCompositor->m_drmRenderNode.fd = -1;
            g_pCompositor->m_instancePath     = std::string(128, 'x');
            Aquamarine::SBackendImplementationOptions backendOpts;
            backendOpts.backendType    = Aquamarine::AQ_BACKEND_NULL;
            g_pCompositor->m_aqBackend = Aquamarine::CBackend::create({backendOpts}, Aquamarine::SBackendOptions{});
            ASSERT_TRUE(g_pCompositor->m_aqBackend);
            g_pEventLoopManager = makeUnique<CEventLoopManager>(m_display.get(), g_pCompositor->m_wlEventLoop);
            Config::watcher()   = makeUnique<Config::CConfigWatcher>();
            Config::mgr()       = makeUnique<Config::Lua::CConfigManager>();
            CConfigValueBase::flushCaches();
            Animation::mgr()           = makeUnique<Animation::CHyprAnimationManager>();
            Config::animationTree()    = makeUnique<Config::CAnimationTreeController>();
            Config::workspaceRuleMgr() = makeUnique<Config::CWorkspaceRuleManager>();
            g_layoutManager            = makeUnique<Layout::CLayoutManager>();
            g_pDecorationPositioner    = makeUnique<CDecorationPositioner>();
            g_pHyprRenderer            = makeUnique<CNullRenderer>();
            if (g_pHyprRenderer->m_cursorTicker)
                wl_event_source_timer_update(g_pHyprRenderer->m_cursorTicker, 0);

            PROTO::presentation = makeUnique<CPresentationProtocol>(&wp_presentation_interface, 2, "constraints-test-presentation");
            PROTO::compositor   = makeUnique<CWLCompositorProtocol>(&wl_compositor_interface, 6, "constraints-test-compositor");
            PROTO::xdgShell     = makeUnique<CXDGShellProtocol>(&xdg_wm_base_interface, 6, "constraints-test-shell");

            m_monitor1 = makeMonitor("mon-1", {0, 0}, {1920, 1080});
            m_monitor2 = makeMonitor("mon-2", {1920, 0}, {1920, 1080});
            State::monitorState()->m_monitors.push_back(m_monitor1);
            State::monitorState()->m_monitors.push_back(m_monitor2);

            m_workspace = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{1}, m_monitor1, "1");
            ASSERT_TRUE(m_workspace);
            m_space = m_workspace->space();
            ASSERT_TRUE(m_space);
            m_space->m_workArea         = {0, 0, 1920, 1080};
            m_space->m_floatingWorkArea = {0, 0, 1920, 1080};

            auto tiled    = makeUnique<CNullTiledAlgorithm>();
            auto floating = makeUnique<CDefaultFloatingAlgorithm>();
            m_floating    = floating.get();
            m_algo        = CAlgorithm::create(std::move(tiled), std::move(floating), m_space);
            m_space->setAlgorithmProvider(m_algo);
        }

        void TearDown() override {
            m_windows.clear();
            m_algo.reset();
            m_space.reset();
            m_workspace.reset();
            m_monitor2.reset();
            m_monitor1.reset();
            if (!m_installedGlobals)
                return;

            PROTO::xdgShell            = std::move(m_previousXdgShell);
            PROTO::compositor          = std::move(m_previousCoreCompositor);
            PROTO::presentation        = std::move(m_previousPresentation);
            g_layoutManager            = std::move(m_previousLayout);
            Config::workspaceRuleMgr() = std::move(m_previousWorkspaceRules);
            g_pDecorationPositioner    = std::move(m_previousDecoPositioner);
            g_pHyprRenderer            = std::move(m_previousRenderer);
            Animation::mgr()           = std::move(m_previousAnimations);
            Config::animationTree()    = std::move(m_previousTree);
            Config::mgr()              = std::move(m_previousConfig);
            Config::watcher()          = std::move(m_previousWatcher);
            if (Config::mgr())
                CConfigValueBase::flushCaches();
            g_pEventLoopManager    = std::move(m_previousEventLoop);
            g_pCompositor          = std::move(m_previousCompositor);
            Event::bus()           = std::move(m_previousEventBus);
            State::monitorState()  = std::move(m_previousMonitorState);
            Desktop::windowState() = std::move(m_previousWindows);
        }

        PHLMONITOR makeMonitor(const std::string& name, const Vector2D& pos, const Vector2D& size) {
            auto output      = makeShared<CConstraintTestOutput>();
            output->name     = name;
            auto mon         = makeShared<Monitor::CMonitor>(output);
            mon->m_self      = mon;
            mon->m_enabled   = true;
            mon->m_position  = pos;
            mon->m_size      = size;
            mon->m_pixelSize = mon->m_transformedSize = size;
            return mon;
        }

        PHLWINDOW makeWindow(bool floating = true, bool inSpace = true, CConstraintStubBackend** outBackend = nullptr) {
            auto  backendPtr = makeUnique<CConstraintStubBackend>();
            auto* raw        = backendPtr.get();
            auto  w          = CWindow::create(std::move(backendPtr));
            Desktop::windowState()->removeSafe(w);
            w->m_isMapped  = true;
            w->m_workspace = m_workspace;
            w->m_monitor   = m_monitor1;
            w->layoutTarget()->setFloating(floating);
            if (inSpace) {
                w->layoutTarget()->setSpaceGhost(m_space);
                m_space->m_targets.emplace_back(w->layoutTarget());
                if (floating)
                    m_algo->m_floatingTargets.emplace_back(w->layoutTarget());
            }
            m_windows.emplace_back(w);
            if (outBackend)
                *outBackend = raw;
            return w;
        }

        std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{nullptr, wl_display_destroy};
        PHLMONITOR                                                 m_monitor1;
        PHLMONITOR                                                 m_monitor2;
        PHLWORKSPACE                                               m_workspace;
        SP<CSpace>                                                 m_space;
        SP<CAlgorithm>                                             m_algo;
        CDefaultFloatingAlgorithm*                                 m_floating = nullptr;
        std::vector<PHLWINDOW>                                     m_windows;

        bool                                                       m_installedGlobals = false;
        UP<CCompositor>                                            m_previousCompositor;
        UP<CEventLoopManager>                                      m_previousEventLoop;
        UP<IHyprRenderer>                                          m_previousRenderer;
        UP<CDecorationPositioner>                                  m_previousDecoPositioner;
        UP<Desktop::CWindowState>                                  m_previousWindows;
        UP<State::CMonitorStateTracker>                            m_previousMonitorState;
        UP<Event::CEventBus>                                       m_previousEventBus;
        UP<Config::CConfigWatcher>                                 m_previousWatcher;
        UP<Config::IConfigManager>                                 m_previousConfig;
        UP<Animation::CHyprAnimationManager>                       m_previousAnimations;
        UP<Config::CAnimationTreeController>                       m_previousTree;
        UP<Config::CWorkspaceRuleManager>                          m_previousWorkspaceRules;
        UP<Layout::CLayoutManager>                                 m_previousLayout;
        UP<CPresentationProtocol>                                  m_previousPresentation;
        UP<CWLCompositorProtocol>                                  m_previousCoreCompositor;
        UP<CXDGShellProtocol>                                      m_previousXdgShell;
    };
}

TEST_F(FloatingConstraintsUnit, SetPositionGlobalClampsSizeHintsAndRecenters) {
    CConstraintStubBackend* backend = nullptr;
    auto                    w       = makeWindow(true, true, &backend);
    backend->m_hints.minSize        = Vector2D{300, 200};
    backend->m_hints.maxSize        = Vector2D{600, 400};

    // Below minSize: expands to {300, 200} around original middle (200, 150) -> pos {50, 50}.
    const CBox SMALL = m_floating->setPositionGlobal(w->layoutTarget(), CBox{100, 100, 200, 100});
    EXPECT_EQ(SMALL, CBox(50, 50, 300, 200));

    // Above maxSize: shrinks to {600, 400} around original middle (900, 800) -> pos {600, 600}.
    const CBox LARGE = m_floating->setPositionGlobal(w->layoutTarget(), CBox{500, 500, 800, 600});
    EXPECT_EQ(LARGE, CBox(600, 600, 600, 400));
}

TEST_F(FloatingConstraintsUnit, KeepOnScreenMultiMonitorReachabilityAndClamping) {
    auto w = makeWindow(true, true);

    // Partially off-screen on M2 (x = 3700 is within M2 [1920..3840 - 48 = 3792]): untouched.
    const CBox ON_M2 = m_floating->setPositionGlobal(w->layoutTarget(), CBox{3700, 100, 400, 300});
    EXPECT_EQ(ON_M2, CBox(3700, 100, 400, 300));

    // Completely off-screen left/top across all monitors: clamped into space workArea {0,0,1920,1080} with KEEP_X=48, KEEP_Y=32.
    const CBox FAR_LEFT_TOP = m_floating->setPositionGlobal(w->layoutTarget(), CBox{-2000, -500, 400, 300});
    EXPECT_EQ(FAR_LEFT_TOP, CBox(48 - 400, 0, 400, 300));

    // Completely off-screen right/bottom across all monitors.
    const CBox FAR_RIGHT_BOT = m_floating->setPositionGlobal(w->layoutTarget(), CBox{9000, 9000, 400, 300});
    EXPECT_EQ(FAR_RIGHT_BOT, CBox(1920 - 48, 1080 - 32, 400, 300));
}

TEST_F(FloatingConstraintsUnit, PinnedWindowExemptFromKeepOnScreen) {
    auto w = makeWindow(true, true);
    w->m_state |= WINDOW_STATE_PINNED;

    const CBox OFF = m_floating->setPositionGlobal(w->layoutTarget(), CBox{-2000, -500, 400, 300});
    EXPECT_EQ(OFF, CBox(-2000, -500, 400, 300));
}

TEST_F(FloatingConstraintsUnit, LayoutManagerSetClientGeomFloatingVsNonFloating) {
    EXPECT_FALSE(g_layoutManager->setClientGeom(CBox{100, 100, 400, 300}, nullptr));

    auto tiled = makeWindow(false, true);
    EXPECT_FALSE(g_layoutManager->setClientGeom(CBox{100, 100, 400, 300}, tiled->layoutTarget()));

    auto floatingNoSpace = makeWindow(true, false);
    EXPECT_FALSE(g_layoutManager->setClientGeom(CBox{100, 100, 400, 300}, floatingNoSpace->layoutTarget()));

    CConstraintStubBackend* backend = nullptr;
    auto                    flt     = makeWindow(true, true, &backend);
    backend->m_hints.maxSize        = Vector2D{500, 350};
    EXPECT_TRUE(g_layoutManager->setClientGeom(CBox{-2000, -500, 800, 600}, flt->layoutTarget()));
    EXPECT_EQ(flt->layoutTarget()->position(), CBox(48 - 500, 0, 500, 350));
}

TEST_F(FloatingConstraintsUnit, RecenterAndRecalculateWorkAreaRefit) {
    CConstraintStubBackend* backend = nullptr;
    auto                    w       = makeWindow(true, true, &backend);

    m_floating->setTargetGeom(CBox{100, 100, 900, 700}, w->layoutTarget());
    EXPECT_EQ(w->layoutTarget()->position(), CBox(100, 100, 900, 700));

    // Recenter after acquiring a tighter maxSize routes lastBox through setPositionGlobal.
    backend->m_hints.maxSize = Vector2D{500, 400};
    m_floating->recenter(w->layoutTarget());
    EXPECT_EQ(w->layoutTarget()->position(), CBox(300, 250, 500, 400));

    // First recalculate initializes m_area; second with shrunken workArea refits floating targets inside new AREA.
    backend->m_hints.maxSize.reset();
    m_floating->setTargetGeom(CBox{1500, 700, 500, 400}, w->layoutTarget());
    m_floating->recalculate();
    m_space->m_floatingWorkArea = {0, 60, 1200, 800};
    m_floating->recalculate();
    EXPECT_EQ(w->layoutTarget()->position(), CBox(700, 460, 500, 400));
}
