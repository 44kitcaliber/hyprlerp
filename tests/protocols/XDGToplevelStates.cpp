#include <Compositor.hpp>
#include <event/EventBus.hpp>
#include <eventLoop/EventLoopManager.hpp>
#include <protocols/PresentationTime.hpp>
#include <protocols/XDGShell.hpp>
#include <protocols/core/Compositor.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <sys/socket.h>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

using namespace Hyprutils::OS;

namespace {
    template <typename T>
    concept HasLayoutMinSize = requires(const T& t) { t.layoutMinSize(); };

    template <typename T>
    concept HasLayoutMaxSize = requires(const T& t) { t.layoutMaxSize(); };

    static_assert(!HasLayoutMinSize<CXDGToplevelResource>, "layoutMinSize must be removed");
    static_assert(!HasLayoutMaxSize<CXDGToplevelResource>, "layoutMaxSize must be removed");

    struct SWireMessage {
        uint32_t              objectID = 0;
        uint32_t              opcode   = 0;
        std::vector<uint32_t> payload;
    };

    class CXDGToplevelStatesTest : public ::testing::Test {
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
            m_previousEventBus       = std::move(Event::bus());
            m_previousPresentation   = std::move(PROTO::presentation);
            m_previousCoreCompositor = std::move(PROTO::compositor);
            m_previousXdgShell       = std::move(PROTO::xdgShell);
            m_installedGlobals       = true;

            Event::bus()                      = makeUnique<Event::CEventBus>();
            Core::compositor()                = makeUnique<Core::CCompositor>(true);
            Core::compositor()->m_wlDisplay   = m_display.get();
            Core::compositor()->m_wlEventLoop = wl_display_get_event_loop(m_display.get());
            EventLoop::mgr()                  = makeUnique<EventLoop::CEventLoopManager>(m_display.get(), Core::compositor()->m_wlEventLoop);
            PROTO::presentation               = makeUnique<CPresentationProtocol>(&wp_presentation_interface, 2, "xdg-states-test-presentation");
            PROTO::compositor                 = makeUnique<CWLCompositorProtocol>(&wl_compositor_interface, 6, "xdg-states-test-compositor");
            PROTO::xdgShell                   = makeUnique<CXDGShellProtocol>(&xdg_wm_base_interface, 6, "xdg-states-test-shell");

            m_wmBase             = makeShared<CXDGWMBase>(makeShared<CXdgWmBase>(m_client, 6, m_nextID++));
            m_wmBase->m_self     = m_wmBase;
            m_wlSurface          = makeShared<CWLSurfaceResource>(makeShared<CWlSurface>(m_client, 6, m_nextID++));
            m_wlSurface->m_self  = m_wlSurface;
            m_xdgSurface         = makeShared<CXDGSurfaceResource>(makeShared<CXdgSurface>(m_client, 6, m_nextID++), m_wmBase, m_wlSurface);
            m_xdgSurface->m_self = m_xdgSurface;
        }

        void TearDown() override {
            m_toplevel.reset();
            m_xdgSurface.reset();
            m_wlSurface.reset();
            m_wmBase.reset();
            if (m_display)
                wl_display_destroy_clients(m_display.get());
            if (!m_installedGlobals)
                return;

            PROTO::xdgShell     = std::move(m_previousXdgShell);
            PROTO::compositor   = std::move(m_previousCoreCompositor);
            PROTO::presentation = std::move(m_previousPresentation);
            EventLoop::mgr()    = std::move(m_previousEventLoop);
            Core::compositor()  = std::move(m_previousCompositor);
            Event::bus()        = std::move(m_previousEventBus);
        }

        SP<CXDGToplevelResource> createToplevel(uint32_t version = 6) {
            auto wire                = makeShared<CXdgToplevel>(m_client, version, m_nextID++);
            auto toplevel            = makeShared<CXDGToplevelResource>(wire, m_xdgSurface);
            toplevel->m_self         = toplevel;
            m_xdgSurface->m_toplevel = toplevel;
            m_toplevel               = toplevel;
            return toplevel;
        }

        void dispatch() {
            ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(m_display.get()), 0), 0);
            wl_display_flush_clients(m_display.get());
        }

        void sendRequest(wl_resource* res, uint32_t opcode, const std::vector<uint32_t>& args = {}) {
            std::vector<uint32_t> msg = {
                wl_resource_get_id(res),
                sc<uint32_t>(((args.size() + 2) * sizeof(uint32_t)) << 16) | opcode,
            };
            msg.insert(msg.end(), args.begin(), args.end());
            const auto bytes = msg.size() * sizeof(uint32_t);
            ASSERT_EQ(send(m_socket.get(), msg.data(), bytes, MSG_NOSIGNAL), sc<ssize_t>(bytes));
            dispatch();
        }

        std::vector<SWireMessage> readWireMessages() {
            std::vector<uint8_t>      raw;
            std::array<uint8_t, 4096> buf{};
            for (;;) {
                const ssize_t n = recv(m_socket.get(), buf.data(), buf.size(), MSG_DONTWAIT);
                if (n <= 0)
                    break;
                raw.insert(raw.end(), buf.data(), buf.data() + n);
            }

            std::vector<SWireMessage> out;
            size_t                    offset = 0;
            while (offset + 8 <= raw.size()) {
                uint32_t header[2] = {};
                std::memcpy(header, raw.data() + offset, 8);
                const uint32_t sizeBytes = header[1] >> 16;
                if (sizeBytes < 8 || offset + sizeBytes > raw.size())
                    break;
                SWireMessage msg;
                msg.objectID       = header[0];
                msg.opcode         = header[1] & 0xFFFFU;
                const size_t words = (sizeBytes - 8) / sizeof(uint32_t);
                msg.payload.resize(words);
                if (words > 0)
                    std::memcpy(msg.payload.data(), raw.data() + offset + 8, words * sizeof(uint32_t));
                out.push_back(std::move(msg));
                offset += sizeBytes;
            }
            return out;
        }

        bool hasState(const SP<CXDGToplevelResource>& toplevel, xdgToplevelState state) const {
            return std::ranges::find(toplevel->m_pendingApply.states, state) != toplevel->m_pendingApply.states.end();
        }

        std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{nullptr, wl_display_destroy};
        CFileDescriptor                                            m_socket;
        wl_client*                                                 m_client = nullptr;
        uint32_t                                                   m_nextID = 2;
        SP<CXDGWMBase>                                             m_wmBase;
        SP<CWLSurfaceResource>                                     m_wlSurface;
        SP<CXDGSurfaceResource>                                    m_xdgSurface;
        SP<CXDGToplevelResource>                                   m_toplevel;

      private:
        bool                             m_installedGlobals = false;
        UP<Core::CCompositor>            m_previousCompositor;
        UP<EventLoop::CEventLoopManager> m_previousEventLoop;
        UP<Event::CEventBus>             m_previousEventBus;
        UP<CPresentationProtocol>        m_previousPresentation;
        UP<CWLCompositorProtocol>        m_previousCoreCompositor;
        UP<CXDGShellProtocol>            m_previousXdgShell;
    };
}

TEST_F(CXDGToplevelStatesTest, InitialStatesHaveNoTiledOrMaximized) {
    auto toplevel = createToplevel(6);
    EXPECT_TRUE(toplevel->m_pendingApply.states.empty());
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_LEFT));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_RIGHT));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_TOP));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_BOTTOM));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_MAXIMIZED));
}

TEST_F(CXDGToplevelStatesTest, SetTiledAndSetMaximizedUpdateExactStates) {
    auto toplevel = createToplevel(6);

    toplevel->setTiled(true);
    EXPECT_TRUE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_LEFT));
    EXPECT_TRUE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_RIGHT));
    EXPECT_TRUE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_TOP));
    EXPECT_TRUE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_BOTTOM));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_MAXIMIZED));
    EXPECT_EQ(toplevel->m_pendingApply.states.size(), 4U);

    toplevel->setMaximized(true);
    EXPECT_TRUE(hasState(toplevel, XDG_TOPLEVEL_STATE_MAXIMIZED));
    EXPECT_EQ(toplevel->m_pendingApply.states.size(), 5U);

    toplevel->setTiled(false);
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_LEFT));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_RIGHT));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_TOP));
    EXPECT_FALSE(hasState(toplevel, XDG_TOPLEVEL_STATE_TILED_BOTTOM));
    EXPECT_TRUE(hasState(toplevel, XDG_TOPLEVEL_STATE_MAXIMIZED));
    EXPECT_EQ(toplevel->m_pendingApply.states.size(), 1U);

    toplevel->setMaximized(false);
    EXPECT_TRUE(toplevel->m_pendingApply.states.empty());
}

TEST_F(CXDGToplevelStatesTest, SetTiledIgnoredBeforeVersionTwo) {
    auto toplevel = createToplevel(1);

    toplevel->setTiled(true);
    EXPECT_TRUE(toplevel->m_pendingApply.states.empty());
}

TEST_F(CXDGToplevelStatesTest, PreMapMaximizeAndUnmaximizeRequestsAreNotIgnored) {
    auto                             toplevel = createToplevel(6);

    std::vector<std::optional<bool>> seen;
    auto                             listener = toplevel->m_events.stateChanged.listen([&] { seen.push_back(toplevel->m_state.requestsMaximize); });

    // Before initial commit (m_initialCommit == true, m_mapped == false)
    sendRequest(toplevel->resource(), 9);  // set_maximized
    sendRequest(toplevel->resource(), 10); // unset_maximized

    // After initial commit, still unmapped
    m_xdgSurface->m_initialCommit = false;
    sendRequest(toplevel->resource(), 9); // set_maximized

    ASSERT_EQ(seen.size(), 3U);
    EXPECT_EQ(seen[0], std::optional<bool>(true));
    EXPECT_EQ(seen[1], std::optional<bool>(false));
    EXPECT_EQ(seen[2], std::optional<bool>(true));
}

TEST_F(CXDGToplevelStatesTest, MappedStateRequestsAlwaysScheduleConfigure) {
    auto toplevel                 = createToplevel(6);
    m_xdgSurface->m_initialCommit = false;
    m_xdgSurface->m_mapped        = true;
    dispatch();
    readWireMessages();

    const std::array<std::pair<uint32_t, std::vector<uint32_t>>, 4> requests = {{
        {9, {}},   // set_maximized
        {10, {}},  // unset_maximized
        {11, {0}}, // set_fullscreen(null)
        {12, {}},  // unset_fullscreen
    }};

    const uint32_t                                                  toplevelID = wl_resource_get_id(toplevel->resource());
    for (const auto& [opcode, args] : requests) {
        sendRequest(toplevel->resource(), opcode, args);
        const auto msgs           = readWireMessages();
        const bool hasToplevelCfg = std::ranges::any_of(msgs, [&](const auto& m) { return m.objectID == toplevelID && m.opcode == 0; });
        EXPECT_TRUE(hasToplevelCfg) << "Expected xdg_toplevel.configure for opcode " << opcode;
    }
}
