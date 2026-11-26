#include "../../hyprctlCompat.hpp"
#include "../../shared.hpp"
#include "../shared.hpp"
#include "tests.hpp"

#include <chrono>
#include <cmath>
#include <format>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>

#include <hyprutils/utils/ScopeGuard.hpp>

namespace {
    struct SBox {
        double x = 0, y = 0, w = 0, h = 0;
    };

    bool near(double a, double b, double tol = 2) {
        return std::abs(a - b) <= tol;
    }

    bool sameBox(const SBox& a, const SBox& b) {
        return near(a.x, b.x) && near(a.y, b.y) && near(a.w, b.w) && near(a.h, b.h);
    }

    SBox parseBox(const std::string& at, const std::string& size) {
        SBox b;
        char comma;
        std::istringstream(at) >> b.x >> comma >> b.y;
        std::istringstream(size) >> b.w >> comma >> b.h;
        return b;
    }

    SBox windowBox(const std::string& klass) {
        getFromSocket(std::format("/dispatch hl.dsp.focus({{ window = 'class:{}' }})", klass));
        Tests::sync();
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        const auto W = getFromSocket("/activewindow");
        return parseBox(Tests::getAttribute(W, "at"), Tests::getAttribute(W, "size"));
    }

    std::string monitorName() {
        const auto WS = getFromSocket("/activeworkspace");
        const auto P  = WS.find("on monitor ") + 11;
        return WS.substr(P, WS.find(':', P) - P);
    }

    SBox monitorBox() {
        const auto NAME = monitorName();
        const auto MON  = getFromSocket("/monitors");
        const auto POS  = MON.find("Monitor " + NAME + " ");
        if (POS == std::string::npos)
            return {};
        const auto BLOCK = MON.substr(POS, MON.find("\n\n", POS) - POS);
        SBox       b;
        char       c;
        const auto AT = BLOCK.find(" at ");
        std::istringstream(BLOCK.substr(AT + 4)) >> b.x >> c >> b.y;
        const auto RES = BLOCK.find('\n') + 1;
        std::istringstream(BLOCK.substr(RES)) >> b.w >> c >> b.h;
        return b;
    }

    struct SMinimizeScope {
        Hyprutils::Utils::CScopeGuard guard = {[] {
            Tests::killAllWindows();
            getFromSocket("/dispatch hl.dsp.focus({ workspace = '1' })");
            getFromSocket("/reload");
        }};
    };

    struct SDragScope {
        SMinimizeScope scope;
        ~SDragScope() {
            getFromSocket("/eval hl.plugin.test.click(272, 0)");
        }
    };

    bool configure(const std::string& klassRegex) {
        getFromSocket("/dispatch hl.dsp.focus({ workspace = '1' })");
        getFromSocket(std::format("/eval hl.monitor({{ output = '{}', reserved = {{ top = 0, right = 0, bottom = 0, left = 0 }} }})", monitorName()));
        getFromSocket(std::format("/eval hl.window_rule({{ match = {{ class = '{}' }}, float = true }})", klassRegex));
        Tests::sync();
        return true;
    }

    void cursorTo(double x, double y) {
        getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", std::lround(x), std::lround(y)));
    }

    void hoverFocus() {
        getFromSocket("/eval hl.config({ input = { follow_mouse = 2, float_switch_override_focus = 2 } })");
    }

    std::string topAt(double x, double y) {
        cursorTo(x, y);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        Tests::sync();
        return Tests::getAttribute(getFromSocket("/activewindow"), "class");
    }

    void placeTwoFloats(const std::string& a, const std::string& b) {
        const auto M = monitorBox();
        for (const auto& [k, x, y] : {std::tuple{a, M.x + 600, M.y + 300}, std::tuple{b, M.x + 800, M.y + 400}}) {
            getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ x = 500, y = 400, window = 'class:{}' }})", k));
            getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:{}' }})", x, y, k));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
    }

    std::string clientField(const std::string& klass, const std::string& field) {
        const auto ALL = getFromSocket("/clients");
        const auto P   = ALL.find("class: " + klass + "\n");
        if (P == std::string::npos)
            return "no such window";
        const auto START = ALL.rfind("Window ", P);
        const auto BLOCK = ALL.substr(START, ALL.find("\n\n", P) - START);
        return Tests::getAttribute(BLOCK, field);
    }

    void minimize(const std::string& klass, const std::string& action) {
        getFromSocket(std::format("/dispatch hl.dsp.window.minimize({{ action = '{}', window = 'class:{}' }})", action, klass));
        Tests::sync();
    }

    void minimizeAnimations(bool enabled = true) {
        getFromSocket("/eval hl.config({ animations = { enabled = true } })");
        getFromSocket(std::format("/eval hl.animation({{ leaf = 'windowsMinimize', enabled = {}, speed = 30, bezier = 'default' }})", enabled ? "true" : "false"));
    }

    std::string ghost(const std::string& klass) {
        return getFromSocket(std::format("/eval hl.plugin.test.expect_minimize_ghost('{}')", klass));
    }

    std::string fallbackGhost(const std::string& klass, bool animating) {
        const auto M = monitorBox();
        return getFromSocket(std::format("/eval hl.plugin.test.expect_minimize_ghost('{}', {}, {}, 64, 32, {})", klass, M.x + (M.w - 64) / 2, M.y + M.h - 32, animating));
    }
}

TEST_CASE(minimizeHidesAndRestores) {
    SDragScope scope;
    configure("^lume-mz-[ab]$");
    hoverFocus();
    SPAWN_KITTY("lume-mz-a");
    SPAWN_KITTY("lume-mz-b");
    placeTwoFloats("lume-mz-a", "lume-mz-b");
    const auto M    = monitorBox();
    const auto AT   = clientField("lume-mz-b", "at");
    const auto SIZE = clientField("lume-mz-b", "size");

    EXPECT(topAt(M.x + 950, M.y + 550), "lume-mz-b");
    cursorTo(M.x + 50, M.y + 50); // outside both: hover must not decide focus below
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mz-b' })"));
    minimize("lume-mz-b", "set");

    EXPECT(clientField("lume-mz-b", "minimized"), "1");
    EXPECT(clientField("lume-mz-a", "minimized"), "0");
    EXPECT(clientField("lume-mz-b", "mapped"), "1");
    EXPECT(clientField("lume-mz-b", "at"), AT);
    EXPECT(clientField("lume-mz-b", "size"), SIZE);
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lume-mz-a");
    EXPECT(topAt(M.x + 950, M.y + 550), "lume-mz-a");

    minimize("lume-mz-b", "unset");
    EXPECT(clientField("lume-mz-b", "minimized"), "0");
    EXPECT(topAt(M.x + 950, M.y + 550), "lume-mz-b");
    EXPECT(clientField("lume-mz-b", "at"), AT);

    minimize("lume-mz-b", "toggle");
    EXPECT(clientField("lume-mz-b", "minimized"), "1");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mz-b' })"));
    Tests::sync();
    EXPECT(clientField("lume-mz-b", "minimized"), "0");
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lume-mz-b");
}

TEST_CASE(minimizeTiledReleasesSlot) {
    SMinimizeScope scope;
    configure("^never-matches$");
    SPAWN_KITTY("lume-mt-a");
    SPAWN_KITTY("lume-mt-b");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    EXPECT(clientField("lume-mt-a", "floating"), "0");
    const auto M      = monitorBox();
    const auto SIZE_A = clientField("lume-mt-a", "size");

    minimize("lume-mt-b", "set");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    const auto AFTER = clientField("lume-mt-a", "size");
    NLog::log("{}tiled A {} -> {} (monitor {}x{})", Colors::YELLOW, SIZE_A, AFTER, M.w, M.h);
    EXPECT(AFTER != SIZE_A, true);
    const auto FULL = parseBox(clientField("lume-mt-a", "at"), AFTER);
    EXPECT(FULL.w > M.w - 80 && FULL.h > M.h - 80, true);

    minimize("lume-mt-b", "unset");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    EXPECT(clientField("lume-mt-a", "size"), SIZE_A);
    EXPECT(clientField("lume-mt-b", "minimized"), "0");
    EXPECT(clientField("lume-mt-b", "size") != "0,0", true);
    EXPECT(clientField("lume-mt-b", "size"), SIZE_A);
}

TEST_CASE(minimizeSkippedByFocusFallback) {
    SMinimizeScope scope;
    configure("^lume-mf-[abc]$");
    SPAWN_KITTY("lume-mf-a");
    SPAWN_KITTY("lume-mf-b");
    SPAWN_KITTY("lume-mf-c", {"-o", "confirm_os_window_close=0"});
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mf-a' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mf-b' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mf-c' })"));
    Tests::sync();

    minimize("lume-mf-b", "set");
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lume-mf-c");
    OK(getFromSocket("/dispatch hl.dsp.window.close({ window = 'class:lume-mf-c' })"));
    for (int i = 0; i < 30 && clientField("lume-mf-c", "mapped") != "no such window"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Tests::sync();

    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lume-mf-a");
    EXPECT(clientField("lume-mf-b", "minimized"), "1");
}

TEST_CASE(minimizeAnimatesToTarget) {
    SDragScope scope;
    configure("^lume-ma-[ab]$");
    hoverFocus();
    minimizeAnimations();
    SPAWN_KITTY("lume-ma-a");
    SPAWN_KITTY("lume-ma-b");
    placeTwoFloats("lume-ma-a", "lume-ma-b");
    const auto M = monitorBox();
    const auto B = windowBox("lume-ma-b");
    EXPECT(topAt(M.x + 950, M.y + 550), "lume-ma-b");
    cursorTo(M.x + 50, M.y + 50);
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-ma-b' })"));
    minimize("lume-ma-b", "set");

    EXPECT(clientField("lume-ma-b", "minimized"), "1");
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lume-ma-a");
    EXPECT(topAt(M.x + 950, M.y + 550), "lume-ma-a");
    OK(fallbackGhost("lume-ma-b", true));

    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(ghost("lume-ma-b"));
    EXPECT(clientField("lume-ma-b", "minimized"), "1");

    minimize("lume-ma-b", "unset");
    EXPECT(clientField("lume-ma-b", "minimized"), "0");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-ma-b' })"));
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lume-ma-b");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-ma-b', {}, {}, {}, {}, true)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_window_fade_below('lume-ma-b', 0.9)"));
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-ma-b', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));
}

TEST_CASE(minimizeReversesMidFlight) {
    SMinimizeScope scope;
    configure("^lume-mr$");
    minimizeAnimations();
    SPAWN_KITTY("lume-mr");
    const auto B = windowBox("lume-mr");

    minimize("lume-mr", "set");
    OK(fallbackGhost("lume-mr", true));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    minimize("lume-mr", "unset");
    OK(ghost("lume-mr"));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-mr', {}, {}, {}, {}, true)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_window_fade_below('lume-mr', 0.99)"));

    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    minimize("lume-mr", "set");
    OK(fallbackGhost("lume-mr", true));
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(ghost("lume-mr"));
    EXPECT(clientField("lume-mr", "minimized"), "1");
}

TEST_CASE(minimizeInstantWhenNotAnimated) {
    SMinimizeScope scope;
    configure("^lume-mi$");
    SPAWN_KITTY("lume-mi");
    const auto B = windowBox("lume-mi");

    getFromSocket("/eval hl.config({ animations = { enabled = false } })");
    minimize("lume-mi", "set");
    EXPECT(clientField("lume-mi", "minimized"), "1");
    OK(ghost("lume-mi"));
    minimize("lume-mi", "unset");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-mi', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));

    minimizeAnimations(false);
    minimize("lume-mi", "set");
    EXPECT(clientField("lume-mi", "minimized"), "1");
    OK(ghost("lume-mi"));
    minimize("lume-mi", "unset");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-mi', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_window_fade_below('lume-mi', 1.01)"));
}

TEST_CASE(minimizeKeepsFloatingMaximized) {
    SMinimizeScope scope;
    configure("^lume-mm$");
    SPAWN_KITTY("lume-mm");
    const auto M = monitorBox();
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 500, y = 400, window = 'class:lume-mm' })"));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:lume-mm' }})", M.x + 100, M.y + 120)));
    Tests::sync();
    const auto RESTORED = windowBox("lume-mm");

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lume-mm' })"));
    Tests::sync();
    const auto MAXED = windowBox("lume-mm");
    EXPECT(sameBox(MAXED, RESTORED), false);
    EXPECT(clientField("lume-mm", "fullscreen"), "1");

    minimizeAnimations();
    minimize("lume-mm", "set");
    EXPECT(clientField("lume-mm", "minimized"), "1");
    EXPECT(clientField("lume-mm", "fullscreen"), "1");
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    EXPECT(clientField("lume-mm", "fullscreen"), "1");

    minimize("lume-mm", "unset");
    EXPECT(clientField("lume-mm", "minimized"), "0");
    EXPECT(clientField("lume-mm", "fullscreen"), "1");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-mm', {}, {}, {}, {}, true)", MAXED.x, MAXED.y, MAXED.w, MAXED.h)));
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-mm', {}, {}, {}, {}, false)", MAXED.x, MAXED.y, MAXED.w, MAXED.h)));
    EXPECT(sameBox(windowBox("lume-mm"), MAXED), true);

    getFromSocket("/eval hl.config({ animations = { enabled = false } })");
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'unset', window = 'class:lume-mm' })"));
    Tests::sync();
    EXPECT(clientField("lume-mm", "fullscreen"), "0");
    EXPECT(sameBox(windowBox("lume-mm"), RESTORED), true);
}

TEST_CASE(minimizedMaximizedIsNotWorkspaceMaximized) {
    SMinimizeScope scope;
    configure("^lume-mw-[ab]$");
    OK(getFromSocket("/eval hl.config({ general = { border_size = 8 } })"));
    OK(getFromSocket("/eval hl.window_rule({ match = { workspace = 'f[1]' }, border_size = 0 })"));
    SPAWN_KITTY("lume-mw-a");
    SPAWN_KITTY("lume-mw-b");

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lume-mw-b' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mw-a' })"));
    Tests::sync();
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "0");

    minimize("lume-mw-b", "set");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mw-a' })"));
    Tests::sync();
    EXPECT(clientField("lume-mw-b", "fullscreen"), "1");
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "8");
}

TEST_CASE(minimizeUpdatesWorkspaceRules) {
    SMinimizeScope scope;
    configure("^never-matches$");
    OK(getFromSocket("/eval hl.config({ general = { border_size = 8 } })"));
    OK(getFromSocket("/eval hl.window_rule({ match = { workspace = 'w[tv1]' }, border_size = 0 })"));
    SPAWN_KITTY("lume-mu-a");
    SPAWN_KITTY("lume-mu-b");
    EXPECT(clientField("lume-mu-a", "floating"), "0");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mu-a' })"));
    Tests::sync();
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "8");

    minimize("lume-mu-b", "set");
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "0");

    minimize("lume-mu-b", "unset");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-mu-a' })"));
    Tests::sync();
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "8");
}

TEST_CASE(minimizePluginTakesOver) {
    SMinimizeScope scope;
    configure("^lume-mp$");
    minimizeAnimations();
    SPAWN_KITTY("lume-mp");
    const auto B = windowBox("lume-mp");

    OK(getFromSocket("/eval hl.plugin.test.set_minimize_takeover(true)"));
    minimize("lume-mp", "set");
    EXPECT(clientField("lume-mp", "minimized"), "1");
    OK(getFromSocket("/eval hl.plugin.test.expect_minimize_snapshot_seen(true)"));
    OK(ghost("lume-mp"));
    minimize("lume-mp", "unset");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-mp', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.set_minimize_takeover(false)"));

    minimize("lume-mp", "set");
    OK(getFromSocket("/eval hl.plugin.test.expect_minimize_snapshot_seen(true)"));
    OK(fallbackGhost("lume-mp", true));
}

TEST_CASE(minimizeCloseAndWorkspaceSwitchMidFlight) {
    SMinimizeScope scope;
    configure("^lume-mc-[ab]$");
    minimizeAnimations();
    SPAWN_KITTY("lume-mc-a", {"-o", "confirm_os_window_close=0"});
    SPAWN_KITTY("lume-mc-b", {"-o", "confirm_os_window_close=0"});

    minimize("lume-mc-a", "set");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    OK(getFromSocket("/dispatch hl.dsp.window.close({ window = 'class:lume-mc-a' })"));
    for (int i = 0; i < 30 && clientField("lume-mc-a", "mapped") != "no such window"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT(clientField("lume-mc-a", "mapped"), "no such window");

    minimize("lume-mc-b", "set");
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '2' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(3800));
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '1' })"));
    Tests::sync();
    EXPECT(clientField("lume-mc-b", "minimized"), "1");
    OK(ghost("lume-mc-b"));
    minimize("lume-mc-b", "unset");
    EXPECT(clientField("lume-mc-b", "minimized"), "0");
}
