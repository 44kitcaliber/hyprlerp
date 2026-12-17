#include <Compositor.hpp>
#include <protocols/GlobalShortcuts.hpp>

#include <gtest/gtest.h>
#include <hyprutils/os/FileDescriptor.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <vector>

using namespace Hyprutils::OS;

namespace {
    struct SWireMessage {
        uint32_t              objectID = 0;
        uint32_t              opcode   = 0;
        std::vector<uint32_t> payload;
    };

    void appendWireString(std::vector<uint32_t>& words, std::string_view value) {
        const uint32_t byteLen  = sc<uint32_t>(value.size() + 1);
        const size_t   wordLen  = (byteLen + sizeof(uint32_t) - 1) / sizeof(uint32_t);
        const size_t   oldWords = words.size();
        words.push_back(byteLen);
        words.resize(oldWords + 1 + wordLen, 0);
        if (!value.empty())
            std::memcpy(words.data() + oldWords + 1, value.data(), value.size());
    }

    class CGlobalShortcutsProtocolTest : public ::testing::Test {
      protected:
        void SetUp() override {
            m_display.reset(wl_display_create());
            ASSERT_NE(m_display, nullptr);

            std::array<int, 2> sockets = {-1, -1};
            ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()), 0);
            CFileDescriptor server{sockets[0]};
            m_socket = CFileDescriptor{sockets[1]};
            m_client = wl_client_create(m_display.get(), server.get());
            ASSERT_NE(m_client, nullptr);
            server.take();

            m_previousCompositor      = std::move(Core::compositor());
            m_previousGlobalShortcuts = std::move(PROTO::globalShortcuts);
            m_installedGlobals        = true;

            Core::compositor()              = makeUnique<Core::CCompositor>(true);
            Core::compositor()->m_wlDisplay = m_display.get();
            PROTO::globalShortcuts     = makeUnique<CGlobalShortcutsProtocol>(&hyprland_global_shortcuts_manager_v1_interface, 1, "global-shortcuts-test");

            PROTO::globalShortcuts->bindManager(m_client, nullptr, 1, m_managerID);
            ASSERT_NE(wl_client_get_object(m_client, m_managerID), nullptr);
        }

        void TearDown() override {
            if (m_display)
                wl_display_destroy_clients(m_display.get());
            m_client = nullptr;
            m_socket.reset();

            if (m_installedGlobals) {
                PROTO::globalShortcuts.reset();
                Core::compositor().reset();
            }
            m_display.reset();

            if (m_installedGlobals) {
                Core::compositor()          = std::move(m_previousCompositor);
                PROTO::globalShortcuts = std::move(m_previousGlobalShortcuts);
            }
        }

        void dispatch() {
            ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(m_display.get()), 0), 0);
            wl_display_flush_clients(m_display.get());
        }

        void sendWireMessageTo(int fd, uint32_t objectID, uint32_t opcode, const std::vector<uint32_t>& payload) {
            std::vector<uint32_t> msg;
            msg.reserve(2 + payload.size());
            const uint32_t sizeBytes = sc<uint32_t>((2 + payload.size()) * sizeof(uint32_t));
            msg.push_back(objectID);
            msg.push_back((sizeBytes << 16) | opcode);
            msg.insert(msg.end(), payload.begin(), payload.end());

            const auto bytes = msg.size() * sizeof(uint32_t);
            ASSERT_EQ(send(fd, msg.data(), bytes, MSG_NOSIGNAL | MSG_DONTWAIT), sc<ssize_t>(bytes));
            dispatch();
        }

        uint32_t registerShortcutOn(int fd, uint32_t managerID, uint32_t shortcutID, std::string_view id, std::string_view appID, std::string_view description,
                                    std::string_view triggerDescription = "") {
            std::vector<uint32_t> payload{shortcutID};
            appendWireString(payload, id);
            appendWireString(payload, appID);
            appendWireString(payload, description);
            appendWireString(payload, triggerDescription);
            sendWireMessageTo(fd, managerID, 0, payload);
            return shortcutID;
        }

        uint32_t registerShortcut(std::string_view id, std::string_view appID, std::string_view description, std::string_view triggerDescription = "") {
            return registerShortcutOn(m_socket.get(), m_managerID, m_nextID++, id, appID, description, triggerDescription);
        }

        void destroyShortcut(uint32_t shortcutID) {
            sendWireMessageTo(m_socket.get(), shortcutID, 0, {});
        }

        std::vector<SWireMessage> readWireMessagesFrom(int fd) {
            wl_display_flush_clients(m_display.get());

            std::vector<uint8_t>      raw;
            std::array<uint8_t, 4096> buf{};
            for (;;) {
                const ssize_t n = recv(fd, buf.data(), buf.size(), MSG_DONTWAIT);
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

        std::vector<SWireMessage> readWireMessages() {
            return readWireMessagesFrom(m_socket.get());
        }

        std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{nullptr, wl_display_destroy};
        CFileDescriptor                                            m_socket;
        wl_client*                                                 m_client           = nullptr;
        uint32_t                                                   m_managerID        = 2;
        uint32_t                                                   m_nextID           = 3;
        bool                                                       m_installedGlobals = false;
        UP<Core::CCompositor>                                            m_previousCompositor;
        UP<CGlobalShortcutsProtocol>                               m_previousGlobalShortcuts;
    };
}

TEST_F(CGlobalShortcutsProtocolTest, tracksRegistrationDestroyAndDisconnect) {
    EXPECT_FALSE(PROTO::globalShortcuts->isTaken("lerp.test", "query"));
    EXPECT_TRUE(PROTO::globalShortcuts->getAllShortcuts().empty());

    const uint32_t firstID = registerShortcut("query", "lerp.test", "First shortcut");
    ASSERT_NE(wl_client_get_object(m_client, firstID), nullptr);

    EXPECT_TRUE(PROTO::globalShortcuts->isTaken("lerp.test", "query"));
    EXPECT_FALSE(PROTO::globalShortcuts->isTaken("query", "lerp.test"));
    EXPECT_FALSE(PROTO::globalShortcuts->isTaken("lerp.test", "other"));

    auto shortcuts = PROTO::globalShortcuts->getAllShortcuts();
    ASSERT_EQ(shortcuts.size(), 1U);
    EXPECT_EQ(shortcuts[0].appid, "lerp.test");
    EXPECT_EQ(shortcuts[0].id, "query");
    EXPECT_EQ(shortcuts[0].description, "First shortcut");

    const uint32_t secondID = registerShortcut("second", "lerp.test", "Second shortcut");
    ASSERT_NE(wl_client_get_object(m_client, secondID), nullptr);
    EXPECT_TRUE(PROTO::globalShortcuts->isTaken("lerp.test", "second"));
    EXPECT_EQ(PROTO::globalShortcuts->getAllShortcuts().size(), 2U);

    // Destroying one shortcut resource removes only that entry.
    destroyShortcut(firstID);
    EXPECT_FALSE(PROTO::globalShortcuts->isTaken("lerp.test", "query"));
    EXPECT_TRUE(PROTO::globalShortcuts->isTaken("lerp.test", "second"));

    shortcuts = PROTO::globalShortcuts->getAllShortcuts();
    ASSERT_EQ(shortcuts.size(), 1U);
    EXPECT_EQ(shortcuts[0].id, "second");

    // Disconnecting the client clears remaining shortcuts.
    wl_client_destroy(m_client);
    m_client = nullptr;

    EXPECT_FALSE(PROTO::globalShortcuts->isTaken("lerp.test", "second"));
    EXPECT_TRUE(PROTO::globalShortcuts->getAllShortcuts().empty());
}

TEST_F(CGlobalShortcutsProtocolTest, sendsPressedAndReleasedWireEvents) {
    const uint32_t shortcutID = registerShortcut("query", "lerp.test", "Wire events");
    ASSERT_NE(wl_client_get_object(m_client, shortcutID), nullptr);

    // Drain any initial protocol chatter before testing events.
    readWireMessages();

    PROTO::globalShortcuts->sendGlobalShortcutEvent("lerp.test", "missing", true);
    PROTO::globalShortcuts->sendGlobalShortcutEvent("lerp.test", "query", true);
    PROTO::globalShortcuts->sendGlobalShortcutEvent("lerp.test", "query", false);

    const auto            messages = readWireMessages();
    std::vector<uint32_t> opcodes;
    for (const auto& msg : messages) {
        if (msg.objectID != shortcutID)
            continue;
        EXPECT_EQ(msg.payload.size(), 3U);
        opcodes.push_back(msg.opcode);
    }

    ASSERT_EQ(opcodes.size(), 2U);
    EXPECT_EQ(opcodes[0], 0U); // pressed
    EXPECT_EQ(opcodes[1], 1U); // released
}
