// client-decorated windows with an xdg_surface geometry offset: the window box is the geometry, no compositor chrome
// uses the xdg-geometry client and reads pixels back through wlr-screencopy
#include "../../hyprctlCompat.hpp"
#include "../../shared.hpp"
#include "../shared.hpp"
#include "build.hpp"
#include "tests.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <regex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include <hyprutils/os/FileDescriptor.hpp>
#include <hyprutils/os/Process.hpp>

using namespace Hyprutils::Memory;
using namespace Hyprutils::OS;

namespace {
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

    constexpr SRGB RED   = {255, 0, 0};
    constexpr SRGB GREEN = {0, 255, 0};

    struct SPlacement {
        int         x = 0, y = 0, w = 0, h = 0;
        std::string monitorName;
        int         monX = 0, monY = 0;
        bool        ok = false;
    };

    class CXdgGeometryClient {
      public:
        explicit CXdgGeometryClient(bool fractional = false) {
            Tests::killAllWindows();

            m_capturePath = std::filesystem::temp_directory_path() / std::format("xdg-geometry-{}.raw", getpid());
            std::filesystem::remove(m_capturePath);
            std::filesystem::remove(m_capturePath.string() + ".status");

            m_process = makeUnique<CProcess>(std::format("{}/xdg-geometry", binaryDir), fractional ? std::vector<std::string>{"fractional"} : std::vector<std::string>{});
            m_process->addEnv("WAYLAND_DISPLAY", WLDISPLAY);

            m_pointerLogPath = std::filesystem::temp_directory_path() / std::format("xdg-geometry-pointer-{}.log", getpid());
            std::filesystem::remove(m_pointerLogPath);
            m_process->addEnv("XDG_GEOMETRY_POINTER_LOG", m_pointerLogPath.string());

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
                if (Tests::windowCount() == 1 && CLIENTS.contains("class: xdg-geometry") && CLIENTS.contains("mapped: 1"))
                    return;

                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }

            kill(m_process->pid(), SIGKILL);
            throw std::exception();
        }

        ~CXdgGeometryClient() {
            if (m_process && Tests::processAlive(m_process->pid()))
                kill(m_process->pid(), SIGKILL);

            m_writeFd.reset();
            m_process.reset();
            std::filesystem::remove(m_capturePath);
            std::filesystem::remove(m_capturePath.string() + ".status");
            std::filesystem::remove(m_pointerLogPath);
        }

        // lines of the client's wl_pointer log ("enter x y", "motion x y", "button code state")
        std::vector<std::string> pointerLog() const {
            std::vector<std::string> lines;
            std::ifstream            f(m_pointerLogPath);
            for (std::string l; std::getline(f, l);)
                lines.emplace_back(l);
            return lines;
        }

        // where the window box is (global layout coordinates) and which monitor it is on
        static SPlacement placement() {
            SPlacement  p;
            const auto  CLIENTS = getFromSocket("/clients");
            std::smatch m;
            if (!std::regex_search(CLIENTS, m, std::regex(R"(at: (-?\d+),(-?\d+)\n\tsize: (\d+),(\d+)\n[^]*?monitor: (\d+))")))
                return p;
            p.x = std::stoi(m[1]);
            p.y = std::stoi(m[2]);
            p.w = std::stoi(m[3]);
            p.h = std::stoi(m[4]);

            const auto  MONITORS = getFromSocket("/monitors");
            std::smatch mm;
            if (!std::regex_search(MONITORS, mm, std::regex(std::format(R"(Monitor (\S+) \(ID {}\):\n\t\d+x\d+@[\d.]+ at (-?\d+)x(-?\d+))", m[5].str()))))
                return p;
            p.monitorName = mm[1];
            p.monX        = std::stoi(mm[2]);
            p.monY        = std::stoi(mm[3]);
            p.ok          = true;
            return p;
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
                    if (s != "done") {
                        NLog::log("{}capture reported {}", Colors::RED, s);
                        return std::nullopt;
                    }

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

      private:
        CUniquePointer<CProcess> m_process;
        CFileDescriptor          m_writeFd;
        std::filesystem::path    m_capturePath;
        std::filesystem::path    m_pointerLogPath;
    };

    // known decoration settings for the uniform-frame tests, restored afterwards
    class CKnownDecorationScope {
      public:
        CKnownDecorationScope() {
            getFromSocket("/eval hl.config({ general = { border_size = 2, col = { active_border = 'rgba(0000ffff)' } }, decoration = { rounding = 10, rounding_power = 2, "
                          "shadow = { enabled = false }, blur = { enabled = false } } })");
        }
        ~CKnownDecorationScope() {
            getFromSocket("/eval hl.config({ general = { col = { active_border = { colors = { 'rgba(33ccffee)', 'rgba(00ff99ee)' }, angle = 45 } } }, "
                          "decoration = { shadow = { enabled = true }, blur = { enabled = true } } })");
        }
    };

    // sets the headless monitor to a fractional scale, restored to 1 afterwards
    class CMonitorScaleScope {
      public:
        explicit CMonitorScaleScope(const std::string& name, double scale) : m_name(name) {
            getFromSocket(std::format("/eval hl.monitor({{ output = '{}', mode = '1920x1080@60', position = '0x0', scale = '{}' }})", m_name, scale));
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        ~CMonitorScaleScope() {
            getFromSocket(std::format("/eval hl.monitor({{ output = '{}', mode = '1920x1080@60', position = '0x0', scale = '1' }})", m_name));
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }

      private:
        std::string m_name;
    };

    // places the (floating) window at a known spot and lets it settle
    bool floatAndMove(int x, int y) {
        const bool OK1 = getFromSocket("/dispatch hl.dsp.window.float({ action = 'set', window = 'class:xdg-geometry' })") == "ok";
        const bool OK2 = getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:xdg-geometry' }})", x, y)) == "ok";
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        return OK1 && OK2;
    }
}

TEST_CASE(xdgGeometryWindowSizeIsGeometry) {
    std::optional<CXdgGeometryClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-geometry client"); }

    ASSERT(floatAndMove(200, 150), true);

    const auto CLIENTS = getFromSocket("/clients");
    EXPECT_CONTAINS(CLIENTS, "at: 200,150");
    EXPECT_CONTAINS(CLIENTS, "size: 260,260");
    EXPECT_CONTAINS(CLIENTS, "clientDecorated: 1");
}

// pointer input must use the same surface origin as the renderer (window box - geometry.pos())
// box top-left + (10,10) is 30px into the 300x300 surface, so the client must see surface-local (30, 30)
TEST_CASE(xdgGeometryPointerCoordsMatchDrawing) {
    std::optional<CXdgGeometryClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-geometry client"); }

    ASSERT(floatAndMove(200, 150), true);

    const auto P = CXdgGeometryClient::placement();
    ASSERT(P.ok, true);

    // last "enter"/"motion" coordinates and the last button line the client saw
    auto lastPos = [&]() -> std::optional<std::pair<double, double>> {
        std::optional<std::pair<double, double>> r;
        for (const auto& l : client->pointerLog()) {
            double x = 0, y = 0;
            char   kind[16];
            if (std::sscanf(l.c_str(), "%15s %lf %lf", kind, &x, &y) == 3 && (std::string(kind) == "enter" || std::string(kind) == "motion"))
                r = {x, y};
        }
        return r;
    };

    // approach from outside the window so the client gets an enter, then land on the probe point
    OK(getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", P.x + 100, P.y + 100)));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    OK(getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", P.x + 10, P.y + 10)));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto POS = lastPos();
    if (!POS)
        FAIL_TEST("Client received no pointer enter/motion");
    NLog::log("{}client saw surface-local {:.2f},{:.2f} for box+(10,10), want 30,30", Colors::YELLOW, POS->first, POS->second);
    EXPECT(std::abs(POS->first - 30.0) <= 1.0, true);
    EXPECT(std::abs(POS->second - 30.0) <= 1.0, true);

    // a click there reaches the client at the same coordinates
    OK(getFromSocket("/eval hl.plugin.test.click(272, 1)"));
    OK(getFromSocket("/eval hl.plugin.test.click(272, 0)"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto LOG     = client->pointerLog();
    bool       pressed = false;
    for (const auto& l : LOG)
        pressed = pressed || l == "button 272 1";
    EXPECT(pressed, true);

    const auto POSAFTER = lastPos();
    ASSERT(POSAFTER.has_value(), true);
    EXPECT(std::abs(POSAFTER->first - 30.0) <= 1.0, true);
    EXPECT(std::abs(POSAFTER->second - 30.0) <= 1.0, true);

    // and the very edge of the box maps to the margin offset, not 0
    OK(getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", P.x + P.w - 10, P.y + P.h - 10)));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto POSFAR = lastPos();
    ASSERT(POSFAR.has_value(), true);
    EXPECT(std::abs(POSFAR->first - (P.w - 10 + 20)) <= 1.0, true);
    EXPECT(std::abs(POSFAR->second - (P.h - 10 + 20)) <= 1.0, true);
}

// uniform frame: only the xdg geometry is drawn in the window box with the compositor's rounding and border, the client's red margin is cropped
TEST_CASE(xdgGeometryUniformFrameCropsMargin) {
    CKnownDecorationScope             decoration;

    std::optional<CXdgGeometryClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-geometry client"); }

    ASSERT(floatAndMove(200, 150), true);

    const auto P = CXdgGeometryClient::placement();
    ASSERT(P.ok, true);
    EXPECT(P.w, 260);
    EXPECT(P.h, 260);

    const auto IMG = client->capture(P.monitorName);
    if (!IMG)
        FAIL_TEST("Could not capture output {}", P.monitorName);

    const int BX = P.x - P.monX, BY = P.y - P.monY;
    NLog::log("{}box at {},{} size {}x{} on {}", Colors::YELLOW, BX, BY, P.w, P.h, P.monitorName);

    // no red anywhere just outside the box, on every side, 1..19 px away: the client's margin is not drawn
    bool anyRed = false;
    for (int d = 1; d <= 19; d += 2) {
        const std::array<std::pair<int, int>, 8> PROBES = {{{BX - d, BY + P.h / 2},
                                                            {BX + P.w - 1 + d, BY + P.h / 2},
                                                            {BX + P.w / 2, BY - d},
                                                            {BX + P.w / 2, BY + P.h - 1 + d},
                                                            {BX - d, BY - d},
                                                            {BX + P.w - 1 + d, BY - d},
                                                            {BX - d, BY + P.h - 1 + d},
                                                            {BX + P.w - 1 + d, BY + P.h - 1 + d}}};
        for (const auto& [x, y] : PROBES) {
            if (IMG->at(x, y) == RED) {
                NLog::log("{}red pixel at {},{} ({} px outside the box)", Colors::RED, x, y, d);
                anyRed = true;
            }
        }
    }
    EXPECT(anyRed, false);

    // content is green at the centre and well inside every edge
    EXPECT(IMG->at(BX + P.w / 2, BY + P.h / 2) == GREEN, true);
    EXPECT(IMG->at(BX + 30, BY + 30) == GREEN, true);
    EXPECT(IMG->at(BX + P.w - 31, BY + P.h - 31) == GREEN, true);

    // the very corner is rounded off (rounding 10): not content
    EXPECT(IMG->at(BX + 1, BY + 1) == GREEN, false);
    EXPECT(IMG->at(BX + P.w - 2, BY + P.h - 2) == GREEN, false);

    // the compositor border is drawn outside the box (CHyprBorderDecoration extents), on the straight edges
    const SRGB BLUE = {0, 0, 255};
    EXPECT(IMG->at(BX - 1, BY + P.h / 2) == BLUE, true);
    EXPECT(IMG->at(BX + P.w, BY + P.h / 2) == BLUE, true);
    EXPECT(IMG->at(BX + P.w / 2, BY - 1) == BLUE, true);
    EXPECT(IMG->at(BX + P.w / 2, BY + P.h) == BLUE, true);
    // and the edge pixel inside the box is still content
    EXPECT(IMG->at(BX, BY + P.h / 2) == GREEN, true);
}

// the cropped-away margin must not take pointer input
TEST_CASE(xdgGeometryUniformFrameMarginTakesNoInput) {

    // the 15px grab area makes the margin point find the window, so the surface hit test has to refuse the margin
    struct SGrabScope {
        SGrabScope() {
            getFromSocket("/eval hl.config({ general = { resize_on_border = true, extend_border_grab_area = 15 } })");
        }
        ~SGrabScope() {
            getFromSocket("/eval hl.config({ general = { resize_on_border = false } })");
        }
    } grab;

    std::optional<CXdgGeometryClient> client;
    try {
        client.emplace();
    } catch (...) { FAIL_TEST("Failed to start xdg-geometry client"); }

    ASSERT(floatAndMove(200, 150), true);

    const auto P = CXdgGeometryClient::placement();
    ASSERT(P.ok, true);

    // move onto the window first so the client has an enter, then into the cropped margin on the left
    OK(getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", P.x + 100, P.y + 100)));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    size_t before = client->pointerLog().size();
    ASSERT(before > 0, true); // sanity: the client did see the pointer inside the box

    OK(getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", P.x - 10, P.y + 50)));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // the margin point (box.x - 10, box.y + 50) is surface-local (10, 70): any enter / motion there would mean the margin took input
    bool       enteredMargin = false;
    const auto LOG           = client->pointerLog();
    for (size_t i = before; i < LOG.size(); ++i) {
        double x = 0, y = 0;
        char   kind[16];
        if (std::sscanf(LOG[i].c_str(), "%15s %lf %lf", kind, &x, &y) == 3 && (std::string(kind) == "enter" || std::string(kind) == "motion") && x < 20.0)
            enteredMargin = true;
    }
    for (size_t i = before; i < LOG.size(); ++i)
        NLog::log("{}pointer log after margin move: {}", Colors::YELLOW, LOG[i]);
    EXPECT(enteredMargin, false);
}

// uniform-frame crop at a fractional scale: the odd geometry offset must not blur the checkerboard, only pure black and white
TEST_CASE(xdgGeometryCropIsPixelSharpAtFractionalScale) {

    struct SPlainScope {
        SPlainScope() {
            getFromSocket("/eval hl.config({ general = { border_size = 0 }, decoration = { rounding = 0, shadow = { enabled = false }, blur = { enabled = false } } })");
        }
        ~SPlainScope() {
            getFromSocket("/eval hl.config({ general = { border_size = 1 }, decoration = { shadow = { enabled = true }, blur = { enabled = true } } })");
        }
    } plain;

    CMonitorScaleScope                scale("HEADLESS-2", 1.5);

    std::optional<CXdgGeometryClient> client;
    try {
        client.emplace(true);
    } catch (...) { FAIL_TEST("Failed to start xdg-geometry client (fractional)"); }

    ASSERT(floatAndMove(200, 150), true);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    const auto P = CXdgGeometryClient::placement();
    ASSERT(P.ok, true);
    EXPECT(P.w, 250);
    EXPECT(P.h, 250);

    const auto IMG = client->capture(P.monitorName);
    if (!IMG)
        FAIL_TEST("Could not capture output {}", P.monitorName);

    // box in output pixels (monitor scale 1.5)
    const int BX = std::lround((P.x - P.monX) * 1.5), BY = std::lround((P.y - P.monY) * 1.5);
    const int BW = std::lround(P.w * 1.5), BH = std::lround(P.h * 1.5);
    NLog::log("{}box at {},{} size {}x{} px on {} ({}x{} capture)", Colors::YELLOW, BX, BY, BW, BH, P.monitorName, IMG->w, IMG->h);
    ASSERT(IMG->w, 1920);

    int black = 0, white = 0, grey = 0;
    for (int y = BY + 20; y < BY + BH - 20; ++y) {
        for (int x = BX + 20; x < BX + BW - 20; ++x) {
            const auto C = IMG->at(x, y);
            const auto M = std::max({C.r, C.g, C.b});
            const auto N = std::min({C.r, C.g, C.b});
            if (M < 20)
                black++;
            else if (N > 235)
                white++;
            else {
                if (grey++ < 5)
                    NLog::log("{}grey pixel at {},{}: {},{},{}", Colors::RED, x, y, C.r, C.g, C.b);
            }
        }
    }
    NLog::log("{}sampled black {} white {} grey {}; sample (BX+30,BY+30)={},{},{} (BX+31,BY+30)={},{},{}", Colors::YELLOW, black, white, grey, IMG->at(BX + 30, BY + 30).r,
              IMG->at(BX + 30, BY + 30).g, IMG->at(BX + 30, BY + 30).b, IMG->at(BX + 31, BY + 30).r, IMG->at(BX + 31, BY + 30).g, IMG->at(BX + 31, BY + 30).b);

    EXPECT(black > 1000, true);
    EXPECT(white > 1000, true);
    EXPECT(grey, 0);
}
