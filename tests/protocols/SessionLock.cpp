#include <Compositor.hpp>
#include <config/ConfigManager.hpp>
#include <config/ConfigValue.hpp>
#include <config/lua/ConfigManager.hpp>
#include <config/shared/inotify/ConfigWatcher.hpp>
#include <desktop/state/FocusState.hpp>
#include <event/EventBus.hpp>
#include <managers/SeatManager.hpp>
#include <managers/SessionLockManager.hpp>
#include <managers/eventLoop/EventLoopManager.hpp>
#include <protocols/LockNotify.hpp>
#include <protocols/SessionLock.hpp>
#include <protocols/core/Seat.hpp>
#include <state/MonitorState.hpp>

#include <gtest/gtest.h>
#include <hyprutils/os/FileDescriptor.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <sys/socket.h>
#include <vector>

#include <ext-session-lock-v1.hpp>
#include <hyprland-lock-notify-v1.hpp>
#include <wayland.hpp>

using namespace Hyprutils::OS;

namespace {
    struct SWireMsg {
        uint32_t              objectID = 0;
        uint32_t              opcode   = 0;
        std::vector<uint32_t> payload;
    };

    void sendWire(int fd, uint32_t objectID, uint32_t opcode, const std::vector<uint32_t>& payload = {}) {
        std::vector<uint32_t> msg;
        msg.reserve(2 + payload.size());
        const uint32_t sizeBytes = sc<uint32_t>((2 + payload.size()) * sizeof(uint32_t));
        msg.push_back(objectID);
        msg.push_back((sizeBytes << 16) | opcode);
        msg.insert(msg.end(), payload.begin(), payload.end());
        const ssize_t bytes = sc<ssize_t>(msg.size() * sizeof(uint32_t));
        ASSERT_EQ(send(fd, msg.data(), bytes, MSG_NOSIGNAL), bytes);
    }

    std::vector<SWireMsg> readWire(int fd) {
        std::vector<uint8_t>      raw;
        std::array<uint8_t, 4096> buf{};
        for (;;) {
            const ssize_t n = recv(fd, buf.data(), buf.size(), MSG_DONTWAIT);
            if (n <= 0)
                break;
            raw.insert(raw.end(), buf.data(), buf.data() + n);
        }

        std::vector<SWireMsg> out;
        size_t                off = 0;
        while (off + 8 <= raw.size()) {
            uint32_t obj = 0, hdr = 0;
            std::memcpy(&obj, raw.data() + off, 4);
            std::memcpy(&hdr, raw.data() + off + 4, 4);
            const uint32_t sizeBytes = hdr >> 16;
            const uint32_t opcode    = hdr & 0xFFFF;
            if (sizeBytes < 8 || off + sizeBytes > raw.size())
                break;
            SWireMsg     m{.objectID = obj, .opcode = opcode};
            const size_t words = (sizeBytes - 8) / 4;
            m.payload.resize(words);
            if (words > 0)
                std::memcpy(m.payload.data(), raw.data() + off + 8, words * 4);
            out.push_back(std::move(m));
            off += sizeBytes;
        }
        return out;
    }

    struct STestClient {
        wl_client*      client = nullptr;
        CFileDescriptor sock;

        void            create(wl_display* display) {
            std::array<int, 2> fds = {-1, -1};
            ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds.data()), 0);
            CFileDescriptor server{fds[0]};
            sock   = CFileDescriptor{fds[1]};
            client = wl_client_create(display, server.get());
            ASSERT_NE(client, nullptr);
            server.take();
        }
    };

    bool hasEvent(const std::vector<SWireMsg>& msgs, uint32_t objectID, uint32_t opcode) {
        for (const auto& m : msgs) {
            if (m.objectID == objectID && m.opcode == opcode)
                return true;
        }
        return false;
    }

    class CSessionLockProtocolTest : public ::testing::Test {
      protected:
        void SetUp() override {
            m_display.reset(wl_display_create());
            ASSERT_NE(m_display, nullptr);

            m_prevEventBus    = std::move(Event::bus());
            m_prevWatcher     = std::move(Config::watcher());
            m_prevConfig      = std::move(Config::mgr());
            m_prevFocusState  = std::move(Desktop::focusState());
            m_prevCompositor  = std::move(g_pCompositor);
            m_prevSeatMgr     = std::move(g_pSeatManager);
            m_prevLockMgr     = std::move(g_pSessionLockManager);
            m_prevEventLoop   = std::move(g_pEventLoopManager);
            m_prevSeat        = std::move(PROTO::seat);
            m_prevSessionLock = std::move(PROTO::sessionLock);
            m_prevLockNotify  = std::move(PROTO::lockNotify);

            Event::bus()                 = makeUnique<Event::CEventBus>();
            m_prevMonState               = std::move(State::monitorState());
            State::monitorState()        = makeUnique<State::CMonitorStateTracker>();
            Desktop::focusState()        = makeShared<Desktop::CFocusState>();
            g_pCompositor                = makeUnique<CCompositor>(true);
            g_pCompositor->m_wlDisplay   = m_display.get();
            g_pCompositor->m_wlEventLoop = wl_display_get_event_loop(m_display.get());
            g_pEventLoopManager          = makeUnique<CEventLoopManager>(m_display.get(), g_pCompositor->m_wlEventLoop);
            Config::watcher()            = makeUnique<Config::CConfigWatcher>();
            Config::mgr()                = makeUnique<Config::Lua::CConfigManager>();
            CConfigValueBase::flushCaches();
            PROTO::seat           = makeUnique<CWLSeatProtocol>(&wl_seat_interface, 9, "seat-lock-test");
            g_pSeatManager        = makeUnique<CSeatManager>();
            PROTO::lockNotify     = makeUnique<CLockNotifyProtocol>(&hyprland_lock_notifier_v1_interface, 1, "lock-notify-test");
            PROTO::sessionLock    = makeUnique<CSessionLockProtocol>(&ext_session_lock_manager_v1_interface, 1, "session-lock-test");
            g_pSessionLockManager = makeUnique<CSessionLockManager>();
        }

        void TearDown() override {
            if (m_display)
                wl_display_destroy_clients(m_display.get());

            g_pSessionLockManager.reset();
            PROTO::sessionLock.reset();
            PROTO::lockNotify.reset();
            g_pSeatManager.reset();
            PROTO::seat.reset();
            g_pEventLoopManager.reset();
            g_pCompositor.reset();
            State::monitorState().reset();
            Desktop::focusState().reset();
            Config::mgr().reset();
            Config::watcher().reset();
            Event::bus().reset();
            m_display.reset();

            PROTO::lockNotify     = std::move(m_prevLockNotify);
            PROTO::sessionLock    = std::move(m_prevSessionLock);
            PROTO::seat           = std::move(m_prevSeat);
            g_pEventLoopManager   = std::move(m_prevEventLoop);
            g_pSessionLockManager = std::move(m_prevLockMgr);
            g_pSeatManager        = std::move(m_prevSeatMgr);
            g_pCompositor         = std::move(m_prevCompositor);
            State::monitorState() = std::move(m_prevMonState);
            Desktop::focusState() = std::move(m_prevFocusState);
            Config::mgr()         = std::move(m_prevConfig);
            Config::watcher()     = std::move(m_prevWatcher);
            Event::bus()          = std::move(m_prevEventBus);
            if (Config::mgr())
                CConfigValueBase::flushCaches();
        }

        void dispatch() {
            ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(m_display.get()), 0), 0);
            wl_display_flush_clients(m_display.get());
        }

        std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{nullptr, &wl_display_destroy};
        UP<Event::CEventBus>                                       m_prevEventBus;
        UP<Config::CConfigWatcher>                                 m_prevWatcher;
        UP<Config::IConfigManager>                                 m_prevConfig;
        SP<Desktop::CFocusState>                                   m_prevFocusState;
        UP<State::CMonitorStateTracker>                            m_prevMonState;
        UP<CCompositor>                                            m_prevCompositor;
        UP<CSeatManager>                                           m_prevSeatMgr;
        UP<CSessionLockManager>                                    m_prevLockMgr;
        UP<CEventLoopManager>                                      m_prevEventLoop;
        UP<CWLSeatProtocol>                                        m_prevSeat;
        UP<CSessionLockProtocol>                                   m_prevSessionLock;
        UP<CLockNotifyProtocol>                                    m_prevLockNotify;
    };

    TEST_F(CSessionLockProtocolTest, LiveLockCannotBeSupersededEvenWhenRestoreEnabled) {
        *CConfigValue<Config::INTEGER>("misc:allow_session_lock_restore").ptr() = 1;

        STestClient legit, second;
        ASSERT_NO_FATAL_FAILURE(legit.create(m_display.get()));
        ASSERT_NO_FATAL_FAILURE(second.create(m_display.get()));

        PROTO::sessionLock->bindManager(legit.client, nullptr, 1, 2);
        PROTO::sessionLock->bindManager(second.client, nullptr, 1, 2);

        ASSERT_NO_FATAL_FAILURE(sendWire(legit.sock.get(), 2, 1, {3}));
        dispatch();

        EXPECT_TRUE(PROTO::sessionLock->isLocked());
        EXPECT_TRUE(g_pSessionLockManager->clientLocked());
        EXPECT_TRUE(hasEvent(readWire(legit.sock.get()), 3, 0)); // locked

        ASSERT_NO_FATAL_FAILURE(sendWire(second.sock.get(), 2, 1, {3}));
        dispatch();

        const auto secondEvents = readWire(second.sock.get());
        EXPECT_TRUE(hasEvent(secondEvents, 3, 1));  // finished
        EXPECT_FALSE(hasEvent(secondEvents, 3, 0)); // must not receive locked

        ASSERT_NO_FATAL_FAILURE(sendWire(second.sock.get(), 3, 2)); // unlock_and_destroy
        dispatch();

        EXPECT_TRUE(PROTO::sessionLock->isLocked());
        EXPECT_TRUE(g_pSessionLockManager->clientLocked());
    }

    TEST_F(CSessionLockProtocolTest, AbandonedLockAllowsRecoveryWhenPermitted) {
        STestClient crashed, denied, recovered;
        ASSERT_NO_FATAL_FAILURE(crashed.create(m_display.get()));
        ASSERT_NO_FATAL_FAILURE(denied.create(m_display.get()));
        ASSERT_NO_FATAL_FAILURE(recovered.create(m_display.get()));

        PROTO::sessionLock->bindManager(crashed.client, nullptr, 1, 2);
        PROTO::sessionLock->bindManager(denied.client, nullptr, 1, 2);
        PROTO::sessionLock->bindManager(recovered.client, nullptr, 1, 2);

        ASSERT_NO_FATAL_FAILURE(sendWire(crashed.sock.get(), 2, 1, {3}));
        dispatch();
        ASSERT_TRUE(PROTO::sessionLock->isLocked());
        ASSERT_TRUE(g_pSessionLockManager->clientLocked());

        wl_client_destroy(crashed.client);
        crashed.client = nullptr;
        crashed.sock.reset();
        dispatch();

        EXPECT_TRUE(PROTO::sessionLock->isLocked());
        EXPECT_FALSE(g_pSessionLockManager->clientLocked());

        *CConfigValue<Config::INTEGER>("misc:allow_session_lock_restore").ptr() = 0;
        g_pCompositor->m_startLocked                                            = false;
        ASSERT_NO_FATAL_FAILURE(sendWire(denied.sock.get(), 2, 1, {3}));
        dispatch();
        EXPECT_TRUE(hasEvent(readWire(denied.sock.get()), 3, 1)); // finished

        *CConfigValue<Config::INTEGER>("misc:allow_session_lock_restore").ptr() = 1;
        ASSERT_NO_FATAL_FAILURE(sendWire(recovered.sock.get(), 2, 1, {3}));
        dispatch();
        EXPECT_TRUE(hasEvent(readWire(recovered.sock.get()), 3, 0)); // locked
        EXPECT_TRUE(PROTO::sessionLock->isLocked());
        EXPECT_TRUE(g_pSessionLockManager->clientLocked());
    }
}
