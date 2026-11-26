// configure states must match what the compositor did
// uses the xdg-states client
#include "../../hyprctlCompat.hpp"
#include "../../shared.hpp"
#include "../shared.hpp"
#include "build.hpp"
#include "tests.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <hyprutils/os/FileDescriptor.hpp>
#include <hyprutils/os/Process.hpp>

using namespace Hyprutils::Memory;
using namespace Hyprutils::OS;

namespace {
    class CXdgStatesClient {
      public:
        CXdgStatesClient(bool first = true) {
            if (first)
                Tests::killAllWindows();

            static unsigned serial          = 0;
            const auto      expectedWindows = first ? 1 : 2;
            m_logPath                       = std::filesystem::temp_directory_path() / std::format("xdg-states-{}-{}.log", getpid(), serial++);
            std::filesystem::remove(m_logPath);

            m_process = makeUnique<CProcess>(std::format("{}/xdg-states", binaryDir), std::vector<std::string>{m_logPath.string()});
            m_process->addEnv("WAYLAND_DISPLAY", WLDISPLAY);

            int pipeFds[2];
            if (pipe(pipeFds) != 0)
                throw std::exception();

            m_writeFd = CFileDescriptor(pipeFds[1]);
            m_process->setStdinFD(pipeFds[0]);

            if (!m_process->runAsync()) {
                close(pipeFds[0]);
                throw std::exception();
            }
            close(pipeFds[0]);

            for (size_t i = 0; i < 50; ++i) {
                if (!Tests::processAlive(m_process->pid()))
                    throw std::exception();

                const auto CLIENTS = getFromSocket("/clients");
                if (Tests::windowCount() == expectedWindows && CLIENTS.contains("class: xdg-states") && CLIENTS.contains("mapped: 1"))
                    return;

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            kill(m_process->pid(), SIGKILL);
            throw std::exception();
        }

        ~CXdgStatesClient() {
            if (m_process && Tests::processAlive(m_process->pid()))
                kill(m_process->pid(), SIGKILL);

            m_writeFd.reset();
            m_process.reset();
            std::filesystem::remove(m_logPath);
        }

        pid_t pid() const {
            return m_process->pid();
        }

        // sends a command to the client and gives the round-trip time to complete
        void command(const std::string& cmd) {
            const std::string LINE = cmd + "\n";
            if (write(m_writeFd.get(), LINE.c_str(), LINE.size()) != sc<ssize_t>(LINE.size()))
                NLog::log("{}CXdgStatesClient: failed to write command {}", Colors::RED, cmd);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }

        // the states of the most recent xdg_toplevel.configure, space separated, or "none"
        std::string latestStates() const {
            std::ifstream file(m_logPath);
            std::string   last;
            std::string   line;
            while (std::getline(file, line)) {
                if (!line.empty())
                    last = line;
            }
            return last;
        }

        // everything the client logged
        std::string fullLog() const {
            std::ifstream file(m_logPath);
            return std::string(std::istreambuf_iterator<char>(file), {});
        }

        // number of xdg_toplevel.configure events received so far
        size_t configureCount() const {
            std::ifstream file(m_logPath);
            std::string   line;
            size_t        n = 0;
            while (std::getline(file, line)) {
                if (!line.empty())
                    n++;
            }
            return n;
        }

      private:
        CUniquePointer<CProcess> m_process;
        CFileDescriptor          m_writeFd;
        std::filesystem::path    m_logPath;
    };
}

static bool hasTiledEdges(const std::string& states) {
    return states.contains("tiled_left") || states.contains("tiled_right") || states.contains("tiled_top") || states.contains("tiled_bottom");
}

TEST_CASE(xdgStatesFloatingHasNoTiledOrMaximized) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    OK(getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto STATES = client->latestStates();
    NLog::log("{}floating states: {}", Colors::YELLOW, STATES);
    EXPECT_NOT(hasTiledEdges(STATES), true);
    EXPECT_NOT(STATES.contains("maximized"), true);
}

TEST_CASE(xdgStatesTiledHasAllTiledEdges) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto STATES = client->latestStates();
    NLog::log("{}tiled states: {}", Colors::YELLOW, STATES);
    EXPECT(STATES.contains("tiled_left"), true);
    EXPECT(STATES.contains("tiled_right"), true);
    EXPECT(STATES.contains("tiled_top"), true);
    EXPECT(STATES.contains("tiled_bottom"), true);
    EXPECT_NOT(STATES.contains("maximized"), true);
}

TEST_CASE(xdgStatesCompositorMaximizeIsAdvertised) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    OK(getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 1");
    EXPECT(client->latestStates().contains("maximized"), true);

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'unset', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 0");
    EXPECT_NOT(client->latestStates().contains("maximized"), true);
}

TEST_CASE(xdgStatesClientMaximizeRequestIsHonored) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    OK(getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    client->command("maximize");
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 1");
    EXPECT(client->latestStates().contains("maximized"), true);

    client->command("unmaximize");
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 0");
    EXPECT_NOT(client->latestStates().contains("maximized"), true);
}

// After a tiled window leaves real fullscreen, the next client maximize request must be honoured, not swallowed
// as a stale "echo" (stock Hyprland swallowed it because it told every window it was maximized).
TEST_CASE(xdgStatesMaximizeAfterFullscreenExitIsHonored) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'fullscreen', action = 'set', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'fullscreen', action = 'unset', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 0");
    EXPECT_NOT(client->latestStates().contains("maximized"), true);

    client->command("maximize");
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 1");
    EXPECT(client->latestStates().contains("maximized"), true);
}

// xdg-shell: the compositor answers unset_maximized with a configure even when nothing changed, so a client
// with a stale idea of its state (GTK believing it is maximized) learns the truth.
TEST_CASE(xdgUnmaximizeWhenNotMaximizedIsAnswered) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    OK(getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 0");

    const auto BEFORE = client->configureCount();
    client->command("unmaximize");
    NLog::log("{}configures before {} after {}", Colors::YELLOW, BEFORE, client->configureCount());
    EXPECT(client->configureCount() > BEFORE, true);
    EXPECT_NOT(client->latestStates().contains("maximized"), true);
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 0");
}

TEST_CASE(xdgMaximizeWhenMaximizedIsAnswered) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    OK(getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    client->command("maximize");
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 1");
    EXPECT(client->latestStates().contains("maximized"), true);

    const auto BEFORE = client->configureCount();
    client->command("maximize");
    NLog::log("{}configures before {} after {}", Colors::YELLOW, BEFORE, client->configureCount());
    EXPECT(client->configureCount() > BEFORE, true);
    EXPECT(client->latestStates().contains("maximized"), true);
    EXPECT_CONTAINS(getFromSocket("/clients"), "fullscreen: 1");
}

// Two independent floating windows must retain maximized state until each is restored.
TEST_CASE(xdgStatesTwoFloatingMaximized) {
    std::optional<CXdgStatesClient> first, second;
    try {
        first.emplace();
        OK(getFromSocket(std::format("/dispatch hl.dsp.window.float({{ action = 'set', window = 'pid:{}' }})", first->pid())));
        first->command("maximize");
        second.emplace(false);
        OK(getFromSocket(std::format("/dispatch hl.dsp.window.float({{ action = 'set', window = 'pid:{}' }})", second->pid())));
        second->command("maximize");
    } catch (...) { FAIL_TEST("Failed to start xdg-states clients"); }

    EXPECT(first->latestStates().contains("maximized"), true);
    EXPECT(second->latestStates().contains("maximized"), true);
    first->command("unmaximize");
    EXPECT_NOT(first->latestStates().contains("maximized"), true);
    EXPECT(second->latestStates().contains("maximized"), true);
}

// set_minimized is a real minimize (window stays mapped, hidden) and wm_capabilities advertises it
// focusing the window by dispatch restores it
TEST_CASE(minimizeByClientRequest) {
    std::optional<CXdgStatesClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-states client"); }

    EXPECT(client->fullLog().contains("caps:") && client->fullLog().contains("minimize"), true);
    EXPECT_CONTAINS(getFromSocket("/clients"), "minimized: 0");

    client->command("minimize");
    auto CLIENTS = getFromSocket("/clients");
    EXPECT_CONTAINS(CLIENTS, "minimized: 1");
    EXPECT_CONTAINS(CLIENTS, "mapped: 1");
    EXPECT_NOT(CLIENTS.contains("special:"), true); // not parked on a special workspace

    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:xdg-states' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_CONTAINS(getFromSocket("/clients"), "minimized: 0");
}
