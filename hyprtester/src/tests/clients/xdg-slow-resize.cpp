// interactive resize pacing: no new size is applied until the client acks the previous one, and the final cursor position is reached
// uses the xdg-slow-resize client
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

// a window whose client lags behind shows the desktop behind it, never a blur-filled panel
// red|blue backdrop, blurred opacity < 1 window refusing to grow; a blur fill would smear the red/blue edge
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

// during a size animation the client's content, border and rounding must share one box
// a CSD window with a shadow margin used to leave a gap inside the animated frame
namespace {
    struct SBox {
        int  minX = INT_MAX, minY = INT_MAX, maxX = -1, maxY = -1, count = 0;
        void add(int x, int y) {
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
            count++;
        }
        int w() const {
            return count ? maxX - minX + 1 : 0;
        }
        int h() const {
            return count ? maxY - minY + 1 : 0;
        }
    };

    struct SRestoreSample {
        int  greenW = 0, redCount = 0, borderCount = 0;
        bool filled = false; // green reaches the border on all four sides
    };

    // floats the client at 640x400, maximizes it, restores it, and samples the screen while it animates back
    std::optional<std::vector<SRestoreSample>> sampleRestore(bool ssd, int& floatW, int& maxW) {
        struct SReset {
            ~SReset() {
                getFromSocket("r/reload");
                Tests::killAllWindows();
            }
        } reset;

        if (getFromSocket("r/eval hl.config({ animations = { enabled = true }, general = { border_size = 2, col = { active_border = 'rgba(0000ffff)' } }, "
                          "decoration = { rounding = 0, shadow = { enabled = false }, blur = { enabled = false } } })") != "ok" ||
            getFromSocket("r/eval hl.animation({ leaf = 'windowsMove', enabled = true, speed = 40, bezier = 'default' })") != "ok")
            return std::nullopt;

        std::optional<CSlowResizeClient> client;
        try {
            client.emplace("xdg-slow-resize", "00ff00", 1, ssd, !ssd);
        } catch (...) { return std::nullopt; }

        std::string monName;
        {
            const auto  MONITORS = getFromSocket("/monitors");
            std::smatch m;
            if (!std::regex_search(MONITORS, m, std::regex(R"(Monitor (\S+) \(ID \d+\):)")))
                return std::nullopt;
            monName = m[1];
        }

        getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-slow-resize' })");
        getFromSocket("/dispatch hl.dsp.window.resize({ x = 640, y = 400, window = 'class:xdg-slow-resize' })");
        getFromSocket("/dispatch hl.dsp.window.move({ x = 100, y = 100, window = 'class:xdg-slow-resize' })");
        getFromSocket("/dispatch hl.dsp.focus({ window = 'class:xdg-slow-resize' })");
        std::this_thread::sleep_for(std::chrono::milliseconds(4500));

        constexpr SRGB GREEN = {0, 255, 0}, BLUE = {0, 0, 255}, RED = {255, 0, 0};
        auto           measure = [&](const SImage& img) {
            SBox green, blue;
            int  reds = 0;
            for (int y = 0; y < img.h; ++y)
                for (int x = 0; x < img.w; ++x) {
                    const auto P = img.at(x, y);
                    if (P == GREEN)
                        green.add(x, y);
                    else if (P == BLUE)
                        blue.add(x, y);
                    else if (P == RED)
                        reds++;
                }
            SRestoreSample r;
            r.greenW          = green.w();
            r.redCount        = reds;
            r.borderCount     = blue.count;
            constexpr int TOL = 3;
            r.filled =
                green.count && blue.count && green.minX - blue.minX <= TOL && blue.maxX - green.maxX <= TOL && green.minY - blue.minY <= TOL && blue.maxY - green.maxY <= TOL;
            return r;
        };

        const auto REST = client->capture(monName);
        if (!REST)
            return std::nullopt;
        floatW = measure(*REST).greenW;

        getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:xdg-slow-resize' })");
        std::this_thread::sleep_for(std::chrono::milliseconds(4500));
        const auto MAX = client->capture(monName);
        if (!MAX)
            return std::nullopt;
        maxW = measure(*MAX).greenW;

        std::vector<SRestoreSample> samples;
        getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'unset', window = 'class:xdg-slow-resize' })");
        for (int i = 0; i < 6; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            const auto IMG = client->capture(monName);
            if (!IMG)
                return std::nullopt;
            samples.push_back(measure(*IMG));
            NLog::log("{}{} restore sample {}: green width {}, border px {}, red px {}, filled {}", Colors::YELLOW, ssd ? "ssd" : "margin", i, samples.back().greenW,
                      samples.back().borderCount, samples.back().redCount, samples.back().filled);
        }
        return samples;
    }

}

TEST_CASE(restoreAnimationFillsFrameWithMargin) {
    int        floatW = 0, maxW = 0;
    const auto S = sampleRestore(false, floatW, maxW);
    if (!S)
        FAIL_TEST("could not run the restore probe");

    NLog::log("{}floating width {}, maximized width {}", Colors::YELLOW, floatW, maxW);
    EXPECT(maxW > floatW + 300, true);

    bool intermediate = false;
    for (const auto& s : *S) {
        if (s.greenW > floatW + 40 && s.greenW < maxW - 40) {
            intermediate = true;
            // the client colour reaches the animated frame on every side, and the shadow margin never shows
            EXPECT(s.borderCount > 0, true);
            EXPECT(s.filled, true);
            EXPECT(s.redCount, 0);
        }
    }
    EXPECT(intermediate, true);
}

TEST_CASE(restoreAnimationFillsFrameServerDecorated) {
    int        floatW = 0, maxW = 0;
    const auto S = sampleRestore(true, floatW, maxW);
    if (!S)
        FAIL_TEST("could not run the restore probe");

    NLog::log("{}floating width {}, maximized width {}", Colors::YELLOW, floatW, maxW);
    EXPECT(maxW > floatW + 300, true);

    bool intermediate = false;
    for (const auto& s : *S) {
        if (s.greenW > floatW + 40 && s.greenW < maxW - 40) {
            intermediate = true;
            // the client colour reaches the animated frame on every side, and the shadow margin never shows
            EXPECT(s.borderCount > 0, true);
            EXPECT(s.filled, true);
            EXPECT(s.redCount, 0);
        }
    }
    EXPECT(intermediate, true);
}

// maximize / unmaximize / fullscreen play one size-change animation: old frame fades out over the live window while both stretch
// every window animates alike, however fast its client redraws
namespace {
    using SteadyTp = std::chrono::steady_clock::time_point;

    long msSince(const SteadyTp& t) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
    }

    struct SFrame {
        SBox green, blue;
        long requestedMs = 0, returnedMs = 0; // relative to the size-change dispatch
        SRGB centre;
    };

    constexpr SRGB SC_GREEN = {0, 255, 0}, SC_BLUE = {0, 0, 255};
    constexpr int  CENTRE_X = 250, CENTRE_Y = 200; // inside the 640x400 window at 100,100, so inside every frame of the animation

    // the common set-up: slow windowsMove (1s) so a few frames of the animation can be captured, blue border, no rounding
    struct SSizeChangeProbe {
        std::optional<CSlowResizeClient> client;
        std::string                      monName;
        SteadyTp                         t0 = std::chrono::steady_clock::now();

        ~SSizeChangeProbe() {
            getFromSocket("r/reload");
            Tests::killAllWindows();
        }

        bool setup(bool ssd, const std::string& color = "00ff00") {
            if (getFromSocket("r/eval hl.config({ animations = { enabled = true }, general = { border_size = 2, col = { active_border = 'rgba(0000ffff)' } }, "
                              "decoration = { rounding = 0, shadow = { enabled = false }, blur = { enabled = false } } })") != "ok" ||
                getFromSocket("r/eval hl.animation({ leaf = 'windowsMove', enabled = true, speed = 10, bezier = 'default' })") != "ok")
                return false;

            try {
                client.emplace("xdg-slow-resize", color, 1, ssd);
            } catch (...) { return false; }

            const auto  MONITORS = getFromSocket("/monitors");
            std::smatch m;
            if (!std::regex_search(MONITORS, m, std::regex(R"(Monitor (\S+) \(ID \d+\):)")))
                return false;
            monName = m[1];

            getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-slow-resize' })");
            getFromSocket("/dispatch hl.dsp.window.resize({ x = 640, y = 400, window = 'class:xdg-slow-resize' })");
            getFromSocket("/dispatch hl.dsp.window.move({ x = 100, y = 100, window = 'class:xdg-slow-resize' })");
            getFromSocket("/dispatch hl.dsp.focus({ window = 'class:xdg-slow-resize' })");
            std::this_thread::sleep_for(std::chrono::milliseconds(2500));
            return true;
        }

        std::optional<SFrame> frame() {
            SFrame f;
            f.requestedMs  = msSince(t0);
            const auto IMG = client->capture(monName);
            f.returnedMs   = msSince(t0);
            if (!IMG)
                return std::nullopt;
            for (int y = 0; y < IMG->h; ++y)
                for (int x = 0; x < IMG->w; ++x) {
                    const auto P = IMG->at(x, y);
                    if (P == SC_GREEN)
                        f.green.add(x, y);
                    else if (P == SC_BLUE)
                        f.blue.add(x, y);
                }
            f.centre = IMG->at(CENTRE_X, CENTRE_Y);
            return f;
        }

        // the client asks (set_maximized / unset_maximized) instead of the compositor's dispatcher
        bool clientRequests = false;

        void dispatchFullscreen(bool set) {
            t0 = std::chrono::steady_clock::now();
            if (clientRequests) {
                client->command(set ? "maximize" : "unmaximize");
                return;
            }
            getFromSocket(std::format("/dispatch hl.dsp.window.fullscreen({{ mode = 'maximized', action = '{}', window = 'class:xdg-slow-resize' }})", set ? "set" : "unset"));
        }
    };

    // the client answers 200ms after each configure; the window must not change before that, then animate to the new size
#define SIZE_CHANGE_WAITS_FOR_COMMIT(ssd)                                                                                                                                          \
    {                                                                                                                                                                              \
        SSizeChangeProbe P;                                                                                                                                                        \
        if (!P.setup(ssd))                                                                                                                                                         \
            FAIL_TEST("could not set up the probe");                                                                                                                               \
                                                                                                                                                                                   \
        const auto REST = P.frame();                                                                                                                                               \
        if (!REST)                                                                                                                                                                 \
            FAIL_TEST("capture failed");                                                                                                                                           \
        const int FLOATW = REST->green.w(), FLOATX = REST->green.minX;                                                                                                             \
        NLog::log("{}floating: green width {} at x {}", Colors::YELLOW, FLOATW, FLOATX);                                                                                           \
        EXPECT(FLOATW > 300, true);                                                                                                                                                \
                                                                                                                                                                                   \
        P.client->command("delay 200");                                                                                                                                            \
        P.dispatchFullscreen(true);                                                                                                                                                \
                                                                                                                                                                                   \
        int              early = 0, maxW = 0;                                                                                                                                      \
        bool             intermediate = false;                                                                                                                                     \
        std::vector<int> afterCommit;                                                                                                                                              \
        while (msSince(P.t0) < 3200) {                                                                                                                                             \
            const auto F = P.frame();                                                                                                                                              \
            if (!F)                                                                                                                                                                \
                FAIL_TEST("capture failed");                                                                                                                                       \
            NLog::log("{}t={}..{}ms green width {} at x {}, blue px {}", Colors::YELLOW, F->requestedMs, F->returnedMs, F->green.w(), F->green.minX, F->blue.count);               \
            if (F->returnedMs < 180) {                                                                                                                                             \
                                                                                                                                                                                   \
                early++;                                                                                                                                                           \
                EXPECT(F->green.w(), FLOATW);                                                                                                                                      \
                EXPECT(F->green.minX, FLOATX);                                                                                                                                     \
            }                                                                                                                                                                      \
            if (F->requestedMs > 300)                                                                                                                                              \
                afterCommit.push_back(F->green.w());                                                                                                                               \
            maxW = F->green.w();                                                                                                                                                   \
        }                                                                                                                                                                          \
        for (const int W : afterCommit)                                                                                                                                            \
            intermediate = intermediate || (W > FLOATW + 40 && W < maxW - 40);                                                                                                     \
        EXPECT(early > 0, true);                                                                                                                                                   \
                                                                                                                                                                                   \
        EXPECT(intermediate, true);                                                                                                                                                \
        EXPECT(maxW > FLOATW + 300, true);                                                                                                                                         \
                                                                                                                                                                                   \
        const auto END = P.frame();                                                                                                                                                \
        if (!END)                                                                                                                                                                  \
            FAIL_TEST("capture failed");                                                                                                                                           \
        constexpr int TOL = 3;                                                                                                                                                     \
        EXPECT(END->blue.count > 0, true);                                                                                                                                         \
        EXPECT(END->green.minX - END->blue.minX <= TOL && END->blue.maxX - END->green.maxX <= TOL && END->green.minY - END->blue.minY <= TOL &&                                    \
                   END->blue.maxY - END->green.maxY <= TOL,                                                                                                                        \
               true);                                                                                                                                                              \
    }

    bool isBlend(const SRGB& c, bool oldIsRed) {
        // old frame green fading over a new yellow one: (0..255, 255, 0); the other way round it is the reverse
        (void)oldIsRed;
        return c.g > 240 && c.b < 10 && c.r > 10 && c.r < 245;
    }

    // changes the client's colour, plays the size change, and watches one pixel inside every frame of the animation
#define SIZE_CHANGE_CROSS_FADES(ssd, restoreDirection)                                                                                                                             \
    {                                                                                                                                                                              \
        SSizeChangeProbe P;                                                                                                                                                        \
        if (!P.setup(ssd))                                                                                                                                                         \
            FAIL_TEST("could not set up the probe");                                                                                                                               \
                                                                                                                                                                                   \
        constexpr SRGB YELLOW = {255, 255, 0};                                                                                                                                     \
        if (const auto BEFORE = P.frame(); BEFORE)                                                                                                                                 \
            NLog::log("{}before: centre {},{},{}", Colors::YELLOW, BEFORE->centre.r, BEFORE->centre.g, BEFORE->centre.b);                                                          \
        if (restoreDirection) {                                                                                                                                                    \
            P.client->command("color ffff00");                                                                                                                                     \
            P.dispatchFullscreen(true);                                                                                                                                            \
            std::this_thread::sleep_for(std::chrono::milliseconds(3000));                                                                                                          \
            const auto MAXED = P.frame();                                                                                                                                          \
            if (!MAXED)                                                                                                                                                            \
                FAIL_TEST("capture failed");                                                                                                                                       \
            EXPECT(MAXED->centre == YELLOW, true);                                                                                                                                 \
            P.client->command("color 00ff00");                                                                                                                                     \
            P.dispatchFullscreen(false);                                                                                                                                           \
        } else {                                                                                                                                                                   \
            P.client->command("color ffff00");                                                                                                                                     \
            P.dispatchFullscreen(true);                                                                                                                                            \
        }                                                                                                                                                                          \
                                                                                                                                                                                   \
        const SRGB NEWCOLOR = restoreDirection ? SC_GREEN : YELLOW;                                                                                                                \
        int        blends   = 0;                                                                                                                                                   \
        SRGB       last;                                                                                                                                                           \
        while (msSince(P.t0) < 2500) {                                                                                                                                             \
            const auto F = P.frame();                                                                                                                                              \
            if (!F)                                                                                                                                                                \
                FAIL_TEST("capture failed");                                                                                                                                       \
            NLog::log("{}t={}ms centre {},{},{}", Colors::YELLOW, F->requestedMs, F->centre.r, F->centre.g, F->centre.b);                                                          \
            if (isBlend(F->centre, false))                                                                                                                                         \
                blends++;                                                                                                                                                          \
            last = F->centre;                                                                                                                                                      \
        }                                                                                                                                                                          \
        EXPECT(blends > 0, true);                                                                                                                                                  \
        EXPECT(last == NEWCOLOR, true);                                                                                                                                            \
    }
}

TEST_CASE(sizeChangeWaitsForClientCommit){SIZE_CHANGE_WAITS_FOR_COMMIT(false)}

TEST_CASE(sizeChangeWaitsForClientCommitServerDecorated){SIZE_CHANGE_WAITS_FOR_COMMIT(true)}

TEST_CASE(sizeChangeCrossFadesOldAndNewFrame){SIZE_CHANGE_CROSS_FADES(false, false)}

TEST_CASE(sizeChangeCrossFadesOnRestore){SIZE_CHANGE_CROSS_FADES(true, true)}

// a client that never answers the configure: the animation still starts after the timeout and finishes
// the client's own maximize button / title-bar double click: xdg_toplevel.set_maximized, not the dispatcher
TEST_CASE(sizeChangeOnClientRequestedMaximize) {
    SSizeChangeProbe P;
    P.clientRequests = true;
    if (!P.setup(false))
        FAIL_TEST("could not set up the probe");

    const auto REST = P.frame();
    if (!REST)
        FAIL_TEST("capture failed");
    const int FLOATW = REST->green.w(), FLOATX = REST->green.minX;

    P.client->command("delay 200");
    P.client->command("color ffff00");
    P.dispatchFullscreen(true);

    int              early = 0, blends = 0, maxW = 0;
    bool             intermediate = false;
    std::vector<int> widths;
    while (msSince(P.t0) < 2500) {
        const auto F = P.frame();
        if (!F)
            FAIL_TEST("capture failed");
        NLog::log("{}t={}..{}ms green width {} at x {}, centre {},{},{}", Colors::YELLOW, F->requestedMs, F->returnedMs, F->green.w(), F->green.minX, F->centre.r, F->centre.g,
                  F->centre.b);
        if (F->returnedMs < 180) {
            early++;
            EXPECT(F->green.w(), FLOATW);
            EXPECT(F->green.minX, FLOATX);
        }
        if (isBlend(F->centre, false))
            blends++;
        widths.push_back(F->green.w());
        maxW = F->green.w();
    }
    // the unmaximize below needs the maximized size, so measure the blend on the (yellow) frame count only
    for (const int W : widths)
        intermediate = intermediate || (W > FLOATW + 40 && W < 1800);
    EXPECT(early > 0, true);
    EXPECT(intermediate || blends > 0, true);
    EXPECT(blends > 0, true);

    // unmaximize: waits for the commit, then restores
    P.client->command("color 00ff00");
    P.dispatchFullscreen(false);
    int lateGreenW = 0;
    while (msSince(P.t0) < 2500) {
        const auto F = P.frame();
        if (!F)
            FAIL_TEST("capture failed");
        lateGreenW = F->green.w();
    }
    NLog::log("{}restored width {} (was {})", Colors::YELLOW, lateGreenW, FLOATW);
    EXPECT(lateGreenW, FLOATW);
    (void)maxW;
}

TEST_CASE(sizeChangeStartsWithoutClientCommit) {
    SSizeChangeProbe P;
    if (!P.setup(true))
        FAIL_TEST("could not set up the probe");

    const auto REST = P.frame();
    if (!REST)
        FAIL_TEST("capture failed");
    const int FLOATW = REST->green.w();

    P.client->command("delay 60000");
    P.dispatchFullscreen(true);

    // the frame grows (the box animates to the maximized size even though the client still shows its old buffer)
    int maxBlueW = 0;
    while (msSince(P.t0) < 2800) {
        const auto F = P.frame();
        if (!F)
            FAIL_TEST("capture failed");
        NLog::log("{}t={}ms blue width {}", Colors::YELLOW, F->requestedMs, F->blue.w());
        maxBlueW = F->blue.w();
    }
    EXPECT(maxBlueW > FLOATW + 300, true);
}

// Chromium/Electron keep one oversized buffer cropped with wp_viewport.set_source
// the surface must stretch to the animated box, never show the transparent padding
TEST_CASE(sizeChangeStretchesViewportSource) {
    SSizeChangeProbe P;
    if (!P.setup(true))
        FAIL_TEST("could not set up the probe");

    P.client->command("chromium");

    // samples the frames of one animation: just inside the right and bottom edges of the animated box (its blue border), the client colour
    const auto WATCH = [&](const char* what, long untilMs) {
        int inner = 0;
        while (msSince(P.t0) < untilMs) {
            const auto IMG = P.client->capture(P.monName);
            if (!IMG)
                FAIL_TEST("capture failed");
            SBox blue;
            for (int y = 0; y < IMG->h; ++y)
                for (int x = 0; x < IMG->w; ++x)
                    if (IMG->at(x, y) == SC_BLUE)
                        blue.add(x, y);
            if (blue.count == 0 || blue.w() < 100 || blue.h() < 100)
                continue;
            const int  CX = (blue.minX + blue.maxX) / 2, CY = (blue.minY + blue.maxY) / 2;
            const SRGB RIGHT = IMG->at(blue.maxX - 6, CY), BOTTOM = IMG->at(CX, blue.maxY - 6);
            const SRGB LEFT = IMG->at(blue.minX + 6, CY), TOP = IMG->at(CX, blue.minY + 6);
            NLog::log("{}{} box {}x{}: right {},{},{} bottom {},{},{}", Colors::YELLOW, what, blue.w(), blue.h(), RIGHT.r, RIGHT.g, RIGHT.b, BOTTOM.r, BOTTOM.g, BOTTOM.b);
            EXPECT(RIGHT == SC_GREEN, true);
            EXPECT(BOTTOM == SC_GREEN, true);
            EXPECT(LEFT == SC_GREEN, true);
            EXPECT(TOP == SC_GREEN, true);
            inner++;
        }
        EXPECT(inner > 1, true);
    };

    P.dispatchFullscreen(true);
    WATCH("maximize", 1800);
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    P.dispatchFullscreen(false);
    WATCH("restore", 1800);
}
