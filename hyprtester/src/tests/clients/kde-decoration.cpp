// KDE server-decoration negotiation: the compositor honours request_mode and hyprctl reports a SERVER-mode surface as not client-decorated
// uses the kde-decoration client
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
    class CKdeDecorationClient {
      public:
        CKdeDecorationClient() {
            Tests::killAllWindows();

            m_logPath = std::filesystem::temp_directory_path() / std::format("kde-decoration-{}.log", getpid());
            std::filesystem::remove(m_logPath);

            m_process = makeUnique<CProcess>(std::format("{}/kde-decoration", binaryDir), std::vector<std::string>{m_logPath.string()});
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
                if (Tests::windowCount() == 1 && CLIENTS.contains("class: kde-decoration") && CLIENTS.contains("mapped: 1"))
                    return;

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            kill(m_process->pid(), SIGKILL);
            throw std::exception();
        }

        ~CKdeDecorationClient() {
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
                NLog::log("{}CKdeDecorationClient: failed to write command {}", Colors::RED, cmd);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }

        // the most recent org_kde_kwin_server_decoration.mode event, or "" if there was none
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

TEST_CASE(kdeDecorationServerRequestIsServerDecorated) {
    std::optional<CKdeDecorationClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start kde-decoration client"); }

    client->command("server");
    EXPECT(client->latestMode(), std::string("server"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 0");
}

TEST_CASE(kdeDecorationClientRequestIsHonored) {
    std::optional<CKdeDecorationClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start kde-decoration client"); }

    client->command("client");
    EXPECT(client->latestMode(), std::string("client"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 1");

    client->command("server");
    EXPECT(client->latestMode(), std::string("server"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "clientDecorated: 0");
}
