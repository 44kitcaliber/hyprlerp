// decoration negotiation: the compositor honours the client's xdg-decoration choice and hyprctl reports client-decorated windows
// uses the xdg-decoration client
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

#include <hyprutils/os/FileDescriptor.hpp>
#include <hyprutils/os/Process.hpp>

using namespace Hyprutils::Memory;
using namespace Hyprutils::OS;

namespace {
    class CXdgDecorationClient {
      public:
        // withDecoration = false starts the client without a decoration object at all
        explicit CXdgDecorationClient(bool withDecoration) {
            Tests::killAllWindows();

            m_logPath = std::filesystem::temp_directory_path() / std::format("xdg-decoration-{}.log", getpid());
            std::filesystem::remove(m_logPath);

            std::vector<std::string> args{m_logPath.string()};
            if (!withDecoration)
                args.emplace_back("none");

            m_process = makeUnique<CProcess>(std::format("{}/xdg-decoration", binaryDir), args);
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
                if (Tests::windowCount() == 1 && CLIENTS.contains("class: xdg-decoration") && CLIENTS.contains("mapped: 1"))
                    return;

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            kill(m_process->pid(), SIGKILL);
            throw std::exception();
        }

        ~CXdgDecorationClient() {
            if (m_process && Tests::processAlive(m_process->pid()))
                kill(m_process->pid(), SIGKILL);

            m_writeFd.reset();
            m_process.reset();
            std::filesystem::remove(m_logPath);
        }

        // sends a command to the client and gives the round-trip time to complete
        void command(const std::string& cmd) {
            const std::string LINE = cmd + "\n";
            if (write(m_writeFd.get(), LINE.c_str(), LINE.size()) != sc<ssize_t>(LINE.size()))
                NLog::log("{}CXdgDecorationClient: failed to write command {}", Colors::RED, cmd);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }

        // the mode of the most recent zxdg_toplevel_decoration_v1.configure, or "" if there was none
        std::string latestMode() const {
            std::ifstream file(m_logPath);
            std::string   last;
            std::string   line;
            while (std::getline(file, line)) {
                if (!line.empty())
                    last = line;
            }
            return last;
        }

      private:
        CUniquePointer<CProcess> m_process;
        CFileDescriptor          m_writeFd;
        std::filesystem::path    m_logPath;
    };
}

TEST_CASE(xdgDecorationDefaultIsServerSide) {
    std::optional<CXdgDecorationClient> client;
    try {
        client.emplace(true);
    } catch (...) { FAIL_TEST("Failed to start xdg-decoration client"); }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto MODE = client->latestMode();
    NLog::log("{}default mode: {}", Colors::YELLOW, MODE);
    EXPECT(MODE, std::string("server_side"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 0");
}

TEST_CASE(xdgDecorationClientSideIsHonored) {
    std::optional<CXdgDecorationClient> client;
    try {
        client.emplace(true);
    } catch (...) { FAIL_TEST("Failed to start xdg-decoration client"); }

    client->command("csd");
    EXPECT(client->latestMode(), std::string("client_side"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 1");

    client->command("ssd");
    EXPECT(client->latestMode(), std::string("server_side"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 0");

    client->command("csd");
    EXPECT(client->latestMode(), std::string("client_side"));

    client->command("unset");
    EXPECT(client->latestMode(), std::string("server_side"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 0");
}

TEST_CASE(xdgDecorationAbsentIsClientDecorated) {
    std::optional<CXdgDecorationClient> client;
    try {
        client.emplace(false);
    } catch (...) { FAIL_TEST("Failed to start xdg-decoration client"); }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    EXPECT(client->latestMode(), std::string(""));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 1");
}
