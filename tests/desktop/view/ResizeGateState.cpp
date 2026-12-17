#include <Compositor.hpp>
#include <animation/AnimationManager.hpp>
#include <config/ConfigValue.hpp>
#include <config/lua/ConfigManager.hpp>
#include <config/shared/animation/AnimationTree.hpp>
#include <config/shared/inotify/ConfigWatcher.hpp>
#include <desktop/state/WindowState.hpp>
#include <desktop/view/window/WaylandBackend.hpp>
#include <desktop/view/window/Window.hpp>
#include <desktop/view/window/WindowBackend.hpp>
#include <event/EventBus.hpp>
#include <layout/LayoutManager.hpp>
#include <eventLoop/EventLoopManager.hpp>
#include <protocols/PresentationTime.hpp>
#include <protocols/XDGShell.hpp>
#include <protocols/core/Compositor.hpp>

#include <array>
#include <memory>
#include <sys/socket.h>
#include <utility>

#include <gtest/gtest.h>

using namespace Desktop::View;
using namespace Hyprutils::OS;

namespace {
    class CResizeGateStateTest : public ::testing::Test {
      protected:
        void SetUp() override {
            m_display.reset(wl_display_create());
            ASSERT_TRUE(m_display);
            std::array<int, 2> sockets = {-1, -1};
            ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()), 0);
            CFileDescriptor server{sockets[0]};
            m_socket = CFileDescriptor{sockets[1]};
            m_client = wl_client_create(m_display.get(), server.get());
            ASSERT_NE(m_client, nullptr);
            server.take();

            m_previousCompositor     = std::move(Core::compositor());
            m_previousEventLoop      = std::move(EventLoop::mgr());
            m_previousWindows        = std::move(Desktop::windowState());
            m_previousEventBus       = std::move(Event::bus());
            m_previousWatcher        = std::move(Config::watcher());
            m_previousConfig         = std::move(Config::mgr());
            m_previousAnimations     = std::move(Animation::mgr());
            m_previousTree           = std::move(Config::animationTree());
            m_previousLayout         = std::move(Layout::mgr());
            m_previousPresentation   = std::move(PROTO::presentation);
            m_previousCoreCompositor = std::move(PROTO::compositor);
            m_previousXdgShell       = std::move(PROTO::xdgShell);
            m_installedGlobals       = true;

            Event::bus()                           = makeUnique<Event::CEventBus>();
            Desktop::windowState()                 = makeUnique<Desktop::CWindowState>();
            Core::compositor()                     = makeUnique<Core::CCompositor>(true);
            Core::compositor()->m_wlDisplay        = m_display.get();
            Core::compositor()->m_wlEventLoop      = wl_display_get_event_loop(m_display.get());
            Core::compositor()->m_drm.fd           = -1;
            Core::compositor()->m_drmRenderNode.fd = -1;
            Core::compositor()->m_instancePath     = std::string(128, 'x');
            EventLoop::mgr()                       = makeUnique<EventLoop::CEventLoopManager>(m_display.get(), Core::compositor()->m_wlEventLoop);
            Config::watcher()                      = makeUnique<Config::CConfigWatcher>();
            Config::mgr()                          = makeUnique<Config::Lua::CConfigManager>();
            CConfigValueBase::flushCaches();
            Animation::mgr()        = makeUnique<Animation::CHyprAnimationManager>();
            Config::animationTree() = makeUnique<Config::CAnimationTreeController>();
            Layout::mgr()           = makeUnique<Layout::CLayoutManager>();
            PROTO::presentation     = makeUnique<CPresentationProtocol>(&wp_presentation_interface, 2, "resize-gate-presentation");
            PROTO::compositor       = makeUnique<CWLCompositorProtocol>(&wl_compositor_interface, 6, "resize-gate-compositor");
            PROTO::xdgShell         = makeUnique<CXDGShellProtocol>(&xdg_wm_base_interface, 6, "resize-gate-xdg-shell");

            m_wmBase                 = makeShared<CXDGWMBase>(makeShared<CXdgWmBase>(m_client, 6, m_nextID++));
            m_wmBase->m_self         = m_wmBase;
            m_wlSurface              = makeShared<CWLSurfaceResource>(makeShared<CWlSurface>(m_client, 6, m_nextID++));
            m_wlSurface->m_self      = m_wlSurface;
            m_xdgSurface             = makeShared<CXDGSurfaceResource>(makeShared<CXdgSurface>(m_client, 6, m_nextID++), m_wmBase, m_wlSurface);
            m_xdgSurface->m_self     = m_xdgSurface;
            m_toplevel               = makeShared<CXDGToplevelResource>(makeShared<CXdgToplevel>(m_client, 6, m_nextID++), m_xdgSurface);
            m_toplevel->m_self       = m_toplevel;
            m_xdgSurface->m_toplevel = m_toplevel;

            m_window = CWindow::create(makeUnique<CWaylandBackend>(m_xdgSurface));
            Desktop::windowState()->removeSafe(m_window);
        }

        void TearDown() override {
            m_window.reset();
            m_toplevel.reset();
            m_xdgSurface.reset();
            m_wlSurface.reset();
            m_wmBase.reset();
            if (m_display)
                wl_display_destroy_clients(m_display.get());
            if (!m_installedGlobals)
                return;

            PROTO::xdgShell         = std::move(m_previousXdgShell);
            PROTO::compositor       = std::move(m_previousCoreCompositor);
            PROTO::presentation     = std::move(m_previousPresentation);
            Layout::mgr()           = std::move(m_previousLayout);
            Animation::mgr()        = std::move(m_previousAnimations);
            Config::animationTree() = std::move(m_previousTree);
            Config::mgr()           = std::move(m_previousConfig);
            Config::watcher()       = std::move(m_previousWatcher);
            if (Config::mgr())
                CConfigValueBase::flushCaches();
            EventLoop::mgr()       = std::move(m_previousEventLoop);
            Core::compositor()     = std::move(m_previousCompositor);
            Desktop::windowState() = std::move(m_previousWindows);
            Event::bus()           = std::move(m_previousEventBus);
        }

        std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{nullptr, wl_display_destroy};
        CFileDescriptor                                            m_socket;
        wl_client*                                                 m_client = nullptr;
        uint32_t                                                   m_nextID = 2;
        SP<CXDGWMBase>                                             m_wmBase;
        SP<CWLSurfaceResource>                                     m_wlSurface;
        SP<CXDGSurfaceResource>                                    m_xdgSurface;
        SP<CXDGToplevelResource>                                   m_toplevel;
        PHLWINDOW                                                  m_window;

      private:
        bool                                 m_installedGlobals = false;
        UP<Core::CCompositor>                m_previousCompositor;
        UP<EventLoop::CEventLoopManager>     m_previousEventLoop;
        UP<Desktop::CWindowState>            m_previousWindows;
        UP<Event::CEventBus>                 m_previousEventBus;
        UP<Config::CConfigWatcher>           m_previousWatcher;
        UP<Config::IConfigManager>           m_previousConfig;
        UP<Animation::CHyprAnimationManager> m_previousAnimations;
        UP<Config::CAnimationTreeController> m_previousTree;
        UP<Layout::CLayoutManager>           m_previousLayout;
        UP<CPresentationProtocol>            m_previousPresentation;
        UP<CWLCompositorProtocol>            m_previousCoreCompositor;
        UP<CXDGShellProtocol>                m_previousXdgShell;
    };
}

TEST(ResizeGateState, AckTrackerHasSizedDistinguishesZeroAndSizedConfigures) {
    CWindowConfigureAckTracker tracker;
    EXPECT_FALSE(tracker.hasSized());

    tracker.add(10, {0, 0});
    EXPECT_FALSE(tracker.hasSized());

    tracker.add(11, {320, 240});
    EXPECT_TRUE(tracker.hasSized());

    EXPECT_EQ(tracker.acknowledge(10), Vector2D(0, 0));
    EXPECT_TRUE(tracker.hasSized());

    EXPECT_EQ(tracker.acknowledge(11), Vector2D(320, 240));
    EXPECT_FALSE(tracker.hasSized());
    EXPECT_TRUE(tracker.empty());
}

TEST_F(CResizeGateStateTest, PendingResizeTransitionsAcrossConfigureAckCommitAndUnmap) {
    auto& backend = m_window->backend();
    EXPECT_FALSE(backend.hasPendingResize());

    // Configure with a non-zero size arms pending resize until ack + commit.
    backend.configure({0, 0, 400, 300}, nullptr, true);
    EXPECT_TRUE(backend.hasPendingResize());

    const uint32_t serial1 = m_xdgSurface->scheduleConfigure();
    m_xdgSurface->m_events.ack.emit(serial1);
    EXPECT_TRUE(backend.hasPendingResize());

    m_xdgSurface->m_events.commit.emit();
    EXPECT_FALSE(backend.hasPendingResize());

    // Zero-size configure does not arm pending resize.
    backend.configure({0, 0, 0, 0}, nullptr, true);
    EXPECT_FALSE(backend.hasPendingResize());

    // Unmap clears awaiting-commit state after ack.
    backend.configure({0, 0, 500, 350}, nullptr, true);
    EXPECT_TRUE(backend.hasPendingResize());
    const uint32_t serial2 = m_xdgSurface->scheduleConfigure();
    m_xdgSurface->m_events.ack.emit(serial2);
    EXPECT_TRUE(backend.hasPendingResize());

    m_xdgSurface->m_events.unmap.emit();
    EXPECT_FALSE(backend.hasPendingResize());
}
