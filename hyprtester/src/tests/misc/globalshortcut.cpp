#include "../../hyprctlCompat.hpp"
#include "../../Log.hpp"
#include "../shared.hpp"
#include "tests.hpp"
#include "../clients/build.hpp"

#include <hyprutils/os/FileDescriptor.hpp>
#include <hyprutils/os/Process.hpp>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <linux/input-event-codes.h>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace Hyprutils::Memory;
using namespace Hyprutils::OS;

namespace {
    std::string registered() {
        std::string out = getFromSocket("/repl hl.global_shortcut_registered('lume.test', 'query')");
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ' || out.back() == '\t'))
            out.pop_back();
        return out;
    }

    bool waitFor(const std::string& want) {
        for (int i = 0; i < 40; ++i) {
            if (registered() == want)
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return false;
    }

    class CInteractiveGlobalShortcutClient {
      public:
        CInteractiveGlobalShortcutClient() {
            static unsigned serial = 0;
            m_logPath              = std::filesystem::temp_directory_path() / std::format("global-shortcut-{}-{}.log", getpid(), serial++);
            std::filesystem::remove(m_logPath);

            m_process = makeUnique<CProcess>(std::format("{}/global-shortcut", binaryDir), std::vector<std::string>{m_logPath.string()});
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
        }

        ~CInteractiveGlobalShortcutClient() {
            if (m_process && Tests::processAlive(m_process->pid()))
                kill(m_process->pid(), SIGKILL);

            m_writeFd.reset();
            m_process.reset();
            std::filesystem::remove(m_logPath);
        }

        pid_t pid() const {
            return m_process->pid();
        }

        void command(const std::string& cmd) {
            const std::string LINE = cmd + "\n";
            if (write(m_writeFd.get(), LINE.c_str(), LINE.size()) != sc<ssize_t>(LINE.size()))
                NLog::log("{}CInteractiveGlobalShortcutClient: failed to write command {}", Colors::RED, cmd);
        }

        std::vector<std::string> readEvents() const {
            std::ifstream            file(m_logPath);
            std::vector<std::string> events;
            std::string              line;
            while (std::getline(file, line)) {
                if (!line.empty())
                    events.push_back(line);
            }
            return events;
        }

        bool waitForEvents(const std::vector<std::string>& expected) const {
            for (int i = 0; i < 40; ++i) {
                if (readEvents() == expected)
                    return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            return false;
        }

      private:
        CUniquePointer<CProcess> m_process;
        CFileDescriptor          m_writeFd;
        std::filesystem::path    m_logPath;
    };
}

TEST_CASE(globalShortcutRegistered) {
    EXPECT(registered(), "false");

    auto client = makeShared<CProcess>(std::format("{}/global-shortcut", binaryDir), std::vector<std::string>{});
    client->addEnv("WAYLAND_DISPLAY", WLDISPLAY);
    client->runAsync();

    EXPECT(waitFor("true"), true);
    EXPECT(registered(), "true");

    kill(client->pid(), SIGKILL);
    client.reset();

    EXPECT(waitFor("false"), true);
    EXPECT(registered(), "false");
}

TEST_CASE(globalShortcutHyprctlOutput) {
    EXPECT(getFromSocket("/globalshortcuts"), "none");
    EXPECT(getFromSocket("j/globalshortcuts"), "[]\n");

    auto client = makeShared<CProcess>(std::format("{}/global-shortcut", binaryDir), std::vector<std::string>{});
    client->addEnv("WAYLAND_DISPLAY", WLDISPLAY);
    client->runAsync();

    EXPECT(waitFor("true"), true);

    const auto PLAIN = getFromSocket("/globalshortcuts");
    EXPECT_CONTAINS(PLAIN, "lume.test:query -> hyprtester query");

    const auto JSON = getFromSocket("j/globalshortcuts");
    EXPECT_CONTAINS(JSON, R"("name": "lume.test:query")");
    EXPECT_CONTAINS(JSON, R"("description": "hyprtester query")");

    kill(client->pid(), SIGKILL);
    client.reset();

    EXPECT(waitFor("false"), true);
    EXPECT(getFromSocket("/globalshortcuts"), "none");
    EXPECT(getFromSocket("j/globalshortcuts"), "[]\n");
}

TEST_CASE(globalShortcutDestroyRemovesState) {
    EXPECT(registered(), "false");

    std::optional<CInteractiveGlobalShortcutClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start interactive global-shortcut client"); }

    ASSERT(waitFor("true"), true);

    client->command("destroy");
    EXPECT(waitFor("false"), true);
    EXPECT(Tests::processAlive(client->pid()), true);
    EXPECT(getFromSocket("/globalshortcuts"), "none");

    client->command("exit");
}

TEST_CASE(globalShortcutPressReleaseDispatch) {
    constexpr uint32_t KEYCODE_Y = KEY_Y + 8;

    EXPECT(registered(), "false");
    OK(getFromSocket("/eval hl.bind('SUPER + Y', hl.dsp.global('lume.test:query'))"));

    // Pressing and releasing while unregistered must be a safe no-op.
    OK(getFromSocket(std::format("/eval hl.plugin.test.keybind(1, 7, {})", KEYCODE_Y)));
    OK(getFromSocket(std::format("/eval hl.plugin.test.keybind(0, 0, {})", KEYCODE_Y)));
    EXPECT(registered(), "false");

    std::optional<CInteractiveGlobalShortcutClient> client;
    try {
        client.emplace();
    } catch (...) {
        getFromSocket("/eval hl.unbind('SUPER + Y')");
        FAIL_TEST("Failed to start interactive global-shortcut client");
    }

    ASSERT(waitFor("true"), true);

    OK(getFromSocket(std::format("/eval hl.plugin.test.keybind(1, 7, {})", KEYCODE_Y)));
    EXPECT(client->waitForEvents({"pressed"}), true);

    OK(getFromSocket(std::format("/eval hl.plugin.test.keybind(0, 0, {})", KEYCODE_Y)));
    EXPECT(client->waitForEvents({"pressed", "released"}), true);

    OK(getFromSocket("/eval hl.unbind('SUPER + Y')"));
    client->command("exit");
}
