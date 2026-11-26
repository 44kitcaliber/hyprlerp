// Interactive resize pacing: while the client has not acked and committed the previous size,
// the compositor must not apply another one, and it must still end up at the final cursor position.
// Uses the xdg-slow-resize client, which logs every configure and commit and answers slowly or not at all.
#include "../../hyprctlCompat.hpp"
#include "../../shared.hpp"
#include "../shared.hpp"
#include "build.hpp"
#include "tests.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <hyprutils/os/FileDescriptor.hpp>
#include <hyprutils/os/Process.hpp>

using namespace Hyprutils::Memory;
using namespace Hyprutils::OS;

namespace {
    struct SLogEntry {
        bool configure = false; // else a commit
        int  w = 0, h = 0;
        long ms = 0;
    };

    struct SRGB {
        int  r = -1, g = -1, b = -1;
        bool operator==(const SRGB&) const = default;
    };

    struct SImage {
        int               w = 0, h = 0;
        std::vector<char> data;

        SRGB              at(int x, int y) const {
            if (x < 0 || y < 0 || x >= w || y >= h)
                return {};
            const auto* p = rc<const unsigned char*>(data.data()) + (sc<size_t>(y) * w + x) * 4;
            return {p[0], p[1], p[2]};
        }
    };

    class CSlowResizeClient {
      public:
        // appId / colour: see the client's usage; `expectWindows` is the number of mapped windows once this one is up
        CSlowResizeClient(const std::string& appId = "xdg-slow-resize", const std::string& color = "", size_t expectWindows = 1, bool ssd = false, bool margin = false) {
            if (expectWindows == 1)
                Tests::killAllWindows();

            static int serial = 0;
            m_logPath         = std::filesystem::temp_directory_path() / std::format("xdg-slow-resize-{}-{}.log", getpid(), serial++);
            m_capturePath     = m_logPath.string() + ".raw";
            std::filesystem::remove(m_logPath);

            std::vector<std::string> args = {m_logPath.string()};
            if (!color.empty()) {
                args.push_back(color);
                args.push_back(appId);
                if (ssd || margin)
                    args.push_back(margin ? "margin" : "ssd");
            }
            m_process = makeUnique<CProcess>(std::format("{}/xdg-slow-resize", binaryDir), args);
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
                if (Tests::windowCount() == sc<int>(expectWindows) && CLIENTS.contains(std::format("class: {}", appId)) && CLIENTS.contains("mapped: 1"))
                    return;

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            kill(m_process->pid(), SIGKILL);
            throw std::exception();
        }

        ~CSlowResizeClient() {
            if (m_process && Tests::processAlive(m_process->pid()))
                kill(m_process->pid(), SIGKILL);

            m_writeFd.reset();
            m_process.reset();
            std::filesystem::remove(m_logPath);
            std::filesystem::remove(m_capturePath);
            std::filesystem::remove(m_capturePath.string() + ".status");
        }

        // screencopies the output through the client; returns std::nullopt on failure
        std::optional<SImage> capture(const std::string& monitorName) {
            std::filesystem::remove(m_capturePath);
            std::filesystem::remove(m_capturePath.string() + ".status");

            const std::string LINE = std::format("capture {} {}\n", monitorName, m_capturePath.string());
            if (write(m_writeFd.get(), LINE.c_str(), LINE.size()) != sc<ssize_t>(LINE.size()))
                return std::nullopt;

            for (size_t i = 0; i < 100; ++i) {
                std::ifstream status(m_capturePath.string() + ".status");
                std::string   s;
                if (status && std::getline(status, s)) {
                    if (s != "done")
                        return std::nullopt;

                    std::ifstream f(m_capturePath, std::ios::binary);
                    SImage        img;
                    f >> img.w >> img.h;
                    f.get(); // newline
                    img.data.resize(sc<size_t>(img.w) * img.h * 4);
                    f.read(img.data.data(), img.data.size());
                    if (!f || img.w <= 0)
                        return std::nullopt;
                    return img;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }

            return std::nullopt;
        }

        void command(const std::string& cmd) {
            const std::string LINE = cmd + "\n";
            if (write(m_writeFd.get(), LINE.c_str(), LINE.size()) != sc<ssize_t>(LINE.size()))
                NLog::log("{}CSlowResizeClient: failed to write command {}", Colors::RED, cmd);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        std::vector<SLogEntry> log() const {
            std::vector<SLogEntry> out;
            std::ifstream          file(m_logPath);
            std::string            line;
            while (std::getline(file, line)) {
                std::istringstream ss(line);
                std::string        kind;
                SLogEntry          e;
                if (!(ss >> kind >> e.w >> e.h >> e.ms))
                    continue;
                e.configure = kind == "configure";
                out.push_back(e);
            }
            return out;
        }

      private:
        CUniquePointer<CProcess> m_process;
        CFileDescriptor          m_writeFd;
        std::filesystem::path    m_logPath;
        std::filesystem::path    m_capturePath;
    };

    // floats the window at 640x400 / 0,0 and binds a right-button resize, cursor just inside the bottom right corner (640 - 10, 400 - 10)
    void prepare() {
        getFromSocket("r/eval hl.unbind('mouse:273')");
        getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-slow-resize' })");
        getFromSocket("/dispatch hl.dsp.window.resize({ x = 640, y = 400, window = 'class:xdg-slow-resize' })");
        getFromSocket("/dispatch hl.dsp.window.move({ x = 0, y = 0, window = 'class:xdg-slow-resize' })");
        getFromSocket("/dispatch hl.dsp.focus({ window = 'class:xdg-slow-resize' })");
        getFromSocket("/dispatch hl.dsp.cursor.move({ x = 630, y = 390 })");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        getFromSocket("r/eval hl.bind('mouse:273', hl.dsp.window.resize(), { mouse = true })");
    }

    void cleanup() {
        getFromSocket("/eval hl.plugin.test.click(273, 0)");
        getFromSocket("r/reload");
        Tests::killAllWindows();
    }

    void moveCursor(int x, int y) {
        getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", x, y));
    }
}

TEST_CASE(resizeWaitsForClient) {
    std::optional<CSlowResizeClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-slow-resize client"); }

    prepare();
    // slower than a mouse event, faster than the compositor's 100 ms timeout: only a commit reopens the gate
    client->command("delay 60");
    const size_t BEFORE = client->log().size();

    OK(getFromSocket("/eval hl.plugin.test.click(273, 1)"));
    // a quick burst, shorter than the client's delay
    for (int i = 1; i <= 4; ++i) {
        moveCursor(630 + i * 20, 390 + i * 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    {
        // the first new size went out, no other may follow before the client answered it
        size_t     sizes = 0;
        const auto LOG   = client->log();
        for (size_t i = BEFORE; i < LOG.size(); ++i)
            sizes += (LOG[i].configure && (LOG[i].w != 640 || LOG[i].h != 400)) ? 1 : 0;
        NLog::log("{}new sizes sent during the burst: {}", Colors::YELLOW, sizes);
        EXPECT(sizes <= 1, true);
    }

    // the client catches up: the final cursor position is applied from the commit, without another mouse event
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    EXPECT_CONTAINS(getFromSocket("/clients"), "size: 720,440");

    OK(getFromSocket("/eval hl.plugin.test.click(273, 0)"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_CONTAINS(getFromSocket("/clients"), "size: 720,440");

    // over the whole drag, a new size only went out after the previous one was committed
    const auto LOG        = client->log();
    long       lastCommit = -1, lastSize = -1;
    bool       ok = true;
    for (size_t i = BEFORE; i < LOG.size(); ++i) {
        if (LOG[i].configure) {
            if (LOG[i].w == 640 && LOG[i].h == 400)
                continue; // the "resizing" state at drag start, same size
            if (lastSize >= 0 && lastCommit < lastSize) {
                NLog::log("{}size configure at {} ms while the one at {} ms was uncommitted", Colors::RED, LOG[i].ms, lastSize);
                ok = false;
            }
            lastSize = LOG[i].ms;
        } else
            lastCommit = LOG[i].ms;
    }
    EXPECT(ok, true);

    // and the client was finally told the final size
    SLogEntry finalConfigure;
    for (const auto& e : LOG)
        if (e.configure)
            finalConfigure = e;
    EXPECT(finalConfigure.w, 720);
    EXPECT(finalConfigure.h, 440);

    cleanup();
}

TEST_CASE(resizeTimeoutKeepsResizing) {
    std::optional<CSlowResizeClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-slow-resize client"); }

    prepare();
    client->command("refuse");

    OK(getFromSocket("/eval hl.plugin.test.click(273, 1)"));
    for (int i = 1; i <= 5; ++i) {
        moveCursor(630 + i * 30, 390 + i * 15);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // the client never honours a size, the box still follows the cursor
    EXPECT_CONTAINS(getFromSocket("/clients"), "size: 790,475");

    OK(getFromSocket("/eval hl.plugin.test.click(273, 0)"));
    EXPECT_CONTAINS(getFromSocket("/clients"), "size: 790,475");

    cleanup();
}

TEST_CASE(resizeFinalSizeAppliedOnRelease) {
    std::optional<CSlowResizeClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-slow-resize client"); }

    prepare();
    client->command("delay 200");

    OK(getFromSocket("/eval hl.plugin.test.click(273, 1)"));
    moveCursor(700, 440);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    moveCursor(820, 500); // gated: the client has not answered the first size
    // release right away, while gated
    OK(getFromSocket("/eval hl.plugin.test.click(273, 0)"));

    EXPECT_CONTAINS(getFromSocket("/clients"), "size: 830,510");

    cleanup();
}

// a window whose client has not drawn the new size yet shows the desktop behind it, never a blur-filled panel.
// Backdrop: pure red | pure blue windows side by side. Foreground: a blurred (opacity < 1) window whose client refuses to grow, placed
// (server-decorated: client-decorated windows never blur) so the red/blue edge runs through the part of its box that is not covered by its surface. With a blur fill the edge is smeared.
TEST_CASE(blurFillAbsentWhileClientLags) {
    // wide blur, no border / rounding / shadow so nothing else touches the edge
    OK(getFromSocket(
        "r/eval hl.config({ general = { border_size = 0 }, decoration = { rounding = 0, shadow = { enabled = false }, blur = { enabled = true, size = 8, passes = 2 } } })"));
    OK(getFromSocket("r/eval hl.window_rule({ name = 'blurfill-fg', match = { class = '^xdg-slow-resize$' }, opacity = '0.5 0.5' })"));

    std::optional<CSlowResizeClient> red, blue, fg;
    int                              monX = 0, monY = 0;
    std::string                      monName;
    try {
        red.emplace("xdg-bd-red", "ff0000", 1);
        getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-bd-red' })");

        // where the windows land: the focused monitor's origin
        {
            const auto  MONITORS = getFromSocket("/monitors");
            std::smatch m;
            std::regex  re(R"(Monitor (\S+) \(ID \d+\):\n\t\d+x\d+@[\d.]+ at (-?\d+)x(-?\d+)[^]*?focused: (yes|no))");
            auto        begin = std::sregex_iterator(MONITORS.begin(), MONITORS.end(), re);
            for (auto it = begin; it != std::sregex_iterator(); ++it) {
                if ((*it)[4] == "yes") {
                    monName = (*it)[1];
                    monX    = std::stoi((*it)[2]);
                    monY    = std::stoi((*it)[3]);
                }
            }
        }
        if (monName.empty())
            FAIL_TEST("no focused monitor");

        auto place = [&](const char* cls, int x, int y, int w, int h) {
            getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ x = {}, y = {}, window = 'class:{}' }})", w, h, cls));
            getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:{}' }})", monX + x, monY + y, cls));
        };

        place("xdg-bd-red", 0, 0, 450, 600);

        blue.emplace("xdg-bd-blue", "0000ff", 2);
        getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-bd-blue' })");
        place("xdg-bd-blue", 450, 0, 450, 600);

        fg.emplace("xdg-slow-resize", "00ff00", 3, true);
        getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-slow-resize' })");
        place("xdg-slow-resize", 100, 100, 200, 200);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    } catch (...) { FAIL_TEST("Failed to start the test clients"); }

    // the foreground client now stops following sizes; the compositor enlarges the box to 500x300 (x 100..600, y 100..400)
    fg->command("refuse");
    getFromSocket("/dispatch hl.dsp.window.resize({ x = 500, y = 300, window = 'class:xdg-slow-resize' })");
    getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:xdg-slow-resize' }})", monX + 100, monY + 100)); // the resize is about the centre
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    const auto CLIENTS = getFromSocket("/clients");
    NLog::log("{}{}", Colors::YELLOW, CLIENTS);

    ASSERT(!monName.empty(), true);

    const auto IMG = fg->capture(monName);
    if (!IMG)
        FAIL_TEST("Could not capture output {}", monName);

    constexpr SRGB RED  = {255, 0, 0};
    constexpr SRGB BLUE = {0, 0, 255};

    auto           expectPixel = [&](int x, int y, SRGB want, const char* what) {
        const auto GOT = IMG->at(x, y);
        NLog::log("{}{} at {},{}: got {},{},{} want {},{},{}", GOT == want ? Colors::GREEN : Colors::RED, what, x, y, GOT.r, GOT.g, GOT.b, want.r, want.g, want.b);
        return GOT == want;
    };

    // the gap (box minus the 200x200 surface) around the red/blue edge at x = 450, below the surface
    EXPECT(expectPixel(448, 350, RED, "gap left of the edge, 2px"), true);
    EXPECT(expectPixel(449, 350, RED, "gap left of the edge, 1px"), true);
    EXPECT(expectPixel(450, 350, BLUE, "gap right of the edge, 1px"), true);
    EXPECT(expectPixel(451, 350, BLUE, "gap right of the edge, 2px"), true);
    // and to the right of the surface at the same height range
    EXPECT(expectPixel(449, 200, RED, "gap beside the surface, left of the edge"), true);
    EXPECT(expectPixel(450, 200, BLUE, "gap beside the surface, right of the edge"), true);

    // control: the surface itself (green, 50% opacity) is drawn over the red backdrop, so it is neither red nor green
    const auto SURF = IMG->at(200, 200);
    NLog::log("{}surface pixel {},{},{}", Colors::YELLOW, SURF.r, SURF.g, SURF.b);
    EXPECT(SURF == RED, false);
    EXPECT(SURF.g > 0, true);

    getFromSocket("r/reload");
    Tests::killAllWindows();
}
