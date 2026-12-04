// menu address protocols: org_kde_kwin_appmenu and gtk_surface1.set_dbus_properties show up as appMenu in hyprctl clients
// uses the appmenu client
#include "../../hyprctlCompat.hpp"
#include "../../shared.hpp"
#include "../shared.hpp"
#include "build.hpp"
#include "tests.hpp"

#include <chrono>
#include <csignal>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include <hyprutils/os/FileDescriptor.hpp>
#include <hyprutils/os/Process.hpp>

using namespace Hyprutils::Memory;
using namespace Hyprutils::OS;

namespace {
    class CAppMenuClient {
      public:
        CAppMenuClient(std::vector<std::string> args = {}) {
            Tests::killAllWindows();

            m_process = makeUnique<CProcess>(std::format("{}/appmenu", binaryDir), std::move(args));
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
                if (Tests::windowCount() == 1 && CLIENTS.contains("class: appmenu") && CLIENTS.contains("mapped: 1"))
                    return;

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            kill(m_process->pid(), SIGKILL);
            throw std::exception();
        }

        ~CAppMenuClient() {
            if (m_process && Tests::processAlive(m_process->pid()))
                kill(m_process->pid(), SIGKILL);

            m_writeFd.reset();
            m_process.reset();
        }

        // sends a command to the client and gives the round-trip time to complete
        void command(const std::string& cmd) {
            const std::string LINE = cmd + "\n";
            if (write(m_writeFd.get(), LINE.c_str(), LINE.size()) != sc<ssize_t>(LINE.size()))
                NLog::log("{}CAppMenuClient: failed to write command {}", Colors::RED, cmd);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }

        bool alive() const {
            return Tests::processAlive(m_process->pid());
        }

      private:
        CUniquePointer<CProcess> m_process;
        CFileDescriptor          m_writeFd;
    };
}

TEST_CASE(appMenuKdeAddressIsReported) {
    std::optional<CAppMenuClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start appmenu client"); }

    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: none");
    EXPECT_CONTAINS(getFromSocket("/clients"), "xwaylandWindowId: 0");
    EXPECT_CONTAINS(getFromSocket("j/clients"), R"("appMenu": null)");

    client->command("kde :1.42 /MenuBar/1");
    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: dbusmenu :1.42 /MenuBar/1");
    EXPECT_CONTAINS(getFromSocket("j/clients"), R"("appMenu": {"type": "dbusmenu", "service": ":1.42", "path": "/MenuBar/1"})");

    client->command("kde :1.42 /MenuBar/2");
    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: dbusmenu :1.42 /MenuBar/2");

    client->command("kde-release");
    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: none");
    EXPECT(client->alive(), true);
}

TEST_CASE(appMenuSetBeforeMapIsReported) {
    std::optional<CAppMenuClient> client;
    try {
        client.emplace(std::vector<std::string>{":1.44", "/MenuBar/7"});
    } catch (...) { FAIL_TEST("Failed to start appmenu client"); }

    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: dbusmenu :1.44 /MenuBar/7");
    EXPECT_CONTAINS(getFromSocket("/activewindow"), "appMenu: dbusmenu :1.44 /MenuBar/7");
}

TEST_CASE(appMenuGtkPropertiesAreReported) {
    std::optional<CAppMenuClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start appmenu client"); }

    client->command("gtk :1.43 /org/hyprland/AppMenuTest/menus/menubar");
    EXPECT_CONTAINS(getFromSocket("/clients"),
                    "appMenu: gmenu :1.43 menubar=/org/hyprland/AppMenuTest/menus/menubar appmenu= application=/org/hyprland/AppMenuTest "
                    "window=/org/hyprland/AppMenuTest/window/1 appid=org.hyprland.AppMenuTest");
    EXPECT_CONTAINS(getFromSocket("j/clients"),
                    R"("appMenu": {"type": "gmenu", "service": ":1.43", "menubarPath": "/org/hyprland/AppMenuTest/menus/menubar", "appMenuPath": "", )"
                    R"("applicationPath": "/org/hyprland/AppMenuTest", "windowPath": "/org/hyprland/AppMenuTest/window/1", "appId": "org.hyprland.AppMenuTest"})");

    // a KDE appmenu address takes precedence over the GTK one
    client->command("kde :1.42 /MenuBar/1");
    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: dbusmenu :1.42 /MenuBar/1");

    client->command("kde-release");
    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: gmenu :1.43");

    client->command("gtk-release");
    EXPECT_CONTAINS(getFromSocket("/clients"), "appMenu: none");
    EXPECT(client->alive(), true);
}
