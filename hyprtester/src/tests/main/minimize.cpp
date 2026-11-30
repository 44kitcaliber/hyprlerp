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
    configure("^lerp-mz-[ab]$");
    hoverFocus();
    SPAWN_KITTY("lerp-mz-a");
    SPAWN_KITTY("lerp-mz-b");
    placeTwoFloats("lerp-mz-a", "lerp-mz-b");
    const auto M    = monitorBox();
    const auto AT   = clientField("lerp-mz-b", "at");
    const auto SIZE = clientField("lerp-mz-b", "size");

    EXPECT(topAt(M.x + 950, M.y + 550), "lerp-mz-b");
    cursorTo(M.x + 50, M.y + 50); // outside both: hover must not decide focus below
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mz-b' })"));
    minimize("lerp-mz-b", "set");

    EXPECT(clientField("lerp-mz-b", "minimized"), "1");
    EXPECT(clientField("lerp-mz-a", "minimized"), "0");
    EXPECT(clientField("lerp-mz-b", "mapped"), "1");
    EXPECT(clientField("lerp-mz-b", "at"), AT);
    EXPECT(clientField("lerp-mz-b", "size"), SIZE);
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lerp-mz-a");
    EXPECT(topAt(M.x + 950, M.y + 550), "lerp-mz-a");

    minimize("lerp-mz-b", "unset");
    EXPECT(clientField("lerp-mz-b", "minimized"), "0");
    EXPECT(topAt(M.x + 950, M.y + 550), "lerp-mz-b");
    EXPECT(clientField("lerp-mz-b", "at"), AT);

    minimize("lerp-mz-b", "toggle");
    EXPECT(clientField("lerp-mz-b", "minimized"), "1");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mz-b' })"));
    Tests::sync();
    EXPECT(clientField("lerp-mz-b", "minimized"), "0");
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lerp-mz-b");
}

TEST_CASE(minimizeTiledReleasesSlot) {
    SMinimizeScope scope;
    configure("^never-matches$");
    SPAWN_KITTY("lerp-mt-a");
    SPAWN_KITTY("lerp-mt-b");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    EXPECT(clientField("lerp-mt-a", "floating"), "0");
    const auto M      = monitorBox();
    const auto SIZE_A = clientField("lerp-mt-a", "size");

    minimize("lerp-mt-b", "set");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    const auto AFTER = clientField("lerp-mt-a", "size");
    NLog::log("{}tiled A {} -> {} (monitor {}x{})", Colors::YELLOW, SIZE_A, AFTER, M.w, M.h);
    EXPECT(AFTER != SIZE_A, true);
    const auto FULL = parseBox(clientField("lerp-mt-a", "at"), AFTER);
    EXPECT(FULL.w > M.w - 80 && FULL.h > M.h - 80, true);

    minimize("lerp-mt-b", "unset");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    EXPECT(clientField("lerp-mt-a", "size"), SIZE_A);
    EXPECT(clientField("lerp-mt-b", "minimized"), "0");
    EXPECT(clientField("lerp-mt-b", "size") != "0,0", true);
    EXPECT(clientField("lerp-mt-b", "size"), SIZE_A);
}

TEST_CASE(minimizeSkippedByFocusFallback) {
    SMinimizeScope scope;
    configure("^lerp-mf-[abc]$");
    SPAWN_KITTY("lerp-mf-a");
    SPAWN_KITTY("lerp-mf-b");
    SPAWN_KITTY("lerp-mf-c", {"-o", "confirm_os_window_close=0"});
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mf-a' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mf-b' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mf-c' })"));
    Tests::sync();

    minimize("lerp-mf-b", "set");
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lerp-mf-c");
    OK(getFromSocket("/dispatch hl.dsp.window.close({ window = 'class:lerp-mf-c' })"));
    for (int i = 0; i < 30 && clientField("lerp-mf-c", "mapped") != "no such window"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Tests::sync();

    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lerp-mf-a");
    EXPECT(clientField("lerp-mf-b", "minimized"), "1");
}

TEST_CASE(minimizeAnimatesToTarget) {
    SDragScope scope;
    configure("^lerp-ma-[ab]$");
    hoverFocus();
    minimizeAnimations();
    SPAWN_KITTY("lerp-ma-a");
    SPAWN_KITTY("lerp-ma-b");
    placeTwoFloats("lerp-ma-a", "lerp-ma-b");
    const auto M = monitorBox();
    const auto B = windowBox("lerp-ma-b");
    EXPECT(topAt(M.x + 950, M.y + 550), "lerp-ma-b");
    cursorTo(M.x + 50, M.y + 50);
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-ma-b' })"));
    minimize("lerp-ma-b", "set");

    EXPECT(clientField("lerp-ma-b", "minimized"), "1");
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lerp-ma-a");
    EXPECT(topAt(M.x + 950, M.y + 550), "lerp-ma-a");
    OK(fallbackGhost("lerp-ma-b", true));

    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(ghost("lerp-ma-b"));
    EXPECT(clientField("lerp-ma-b", "minimized"), "1");

    minimize("lerp-ma-b", "unset");
    EXPECT(clientField("lerp-ma-b", "minimized"), "0");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-ma-b' })"));
    EXPECT(Tests::getAttribute(getFromSocket("/activewindow"), "class"), "lerp-ma-b");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-ma-b', {}, {}, {}, {}, true)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_window_fade_below('lerp-ma-b', 0.9)"));
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-ma-b', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));
}

TEST_CASE(minimizeReversesMidFlight) {
    SMinimizeScope scope;
    configure("^lerp-mr$");
    minimizeAnimations();
    SPAWN_KITTY("lerp-mr");
    const auto B = windowBox("lerp-mr");

    minimize("lerp-mr", "set");
    OK(fallbackGhost("lerp-mr", true));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    minimize("lerp-mr", "unset");
    OK(ghost("lerp-mr"));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-mr', {}, {}, {}, {}, true)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_window_fade_below('lerp-mr', 0.99)"));

    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    minimize("lerp-mr", "set");
    OK(fallbackGhost("lerp-mr", true));
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(ghost("lerp-mr"));
    EXPECT(clientField("lerp-mr", "minimized"), "1");
}

TEST_CASE(minimizeInstantWhenNotAnimated) {
    SMinimizeScope scope;
    configure("^lerp-mi$");
    SPAWN_KITTY("lerp-mi");
    const auto B = windowBox("lerp-mi");

    getFromSocket("/eval hl.config({ animations = { enabled = false } })");
    minimize("lerp-mi", "set");
    EXPECT(clientField("lerp-mi", "minimized"), "1");
    OK(ghost("lerp-mi"));
    minimize("lerp-mi", "unset");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-mi', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));

    minimizeAnimations(false);
    minimize("lerp-mi", "set");
    EXPECT(clientField("lerp-mi", "minimized"), "1");
    OK(ghost("lerp-mi"));
    minimize("lerp-mi", "unset");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-mi', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_window_fade_below('lerp-mi', 1.01)"));
}

TEST_CASE(minimizeKeepsFloatingMaximized) {
    SMinimizeScope scope;
    configure("^lerp-mm$");
    SPAWN_KITTY("lerp-mm");
    const auto M = monitorBox();
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 500, y = 400, window = 'class:lerp-mm' })"));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:lerp-mm' }})", M.x + 100, M.y + 120)));
    Tests::sync();
    const auto RESTORED = windowBox("lerp-mm");

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lerp-mm' })"));
    Tests::sync();
    const auto MAXED = windowBox("lerp-mm");
    EXPECT(sameBox(MAXED, RESTORED), false);
    EXPECT(clientField("lerp-mm", "fullscreen"), "1");

    minimizeAnimations();
    minimize("lerp-mm", "set");
    EXPECT(clientField("lerp-mm", "minimized"), "1");
    EXPECT(clientField("lerp-mm", "fullscreen"), "1");
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    EXPECT(clientField("lerp-mm", "fullscreen"), "1");

    minimize("lerp-mm", "unset");
    EXPECT(clientField("lerp-mm", "minimized"), "0");
    EXPECT(clientField("lerp-mm", "fullscreen"), "1");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-mm', {}, {}, {}, {}, true)", MAXED.x, MAXED.y, MAXED.w, MAXED.h)));
    std::this_thread::sleep_for(std::chrono::milliseconds(3600));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-mm', {}, {}, {}, {}, false)", MAXED.x, MAXED.y, MAXED.w, MAXED.h)));
    EXPECT(sameBox(windowBox("lerp-mm"), MAXED), true);

    getFromSocket("/eval hl.config({ animations = { enabled = false } })");
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'unset', window = 'class:lerp-mm' })"));
    Tests::sync();
    EXPECT(clientField("lerp-mm", "fullscreen"), "0");
    EXPECT(sameBox(windowBox("lerp-mm"), RESTORED), true);
}

TEST_CASE(minimizedMaximizedIsNotWorkspaceMaximized) {
    SMinimizeScope scope;
    configure("^lerp-mw-[ab]$");
    OK(getFromSocket("/eval hl.config({ general = { border_size = 8 } })"));
    OK(getFromSocket("/eval hl.window_rule({ match = { workspace = 'f[1]' }, border_size = 0 })"));
    SPAWN_KITTY("lerp-mw-a");
    SPAWN_KITTY("lerp-mw-b");

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lerp-mw-b' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mw-a' })"));
    Tests::sync();
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "0");

    minimize("lerp-mw-b", "set");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mw-a' })"));
    Tests::sync();
    EXPECT(clientField("lerp-mw-b", "fullscreen"), "1");
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "8");
}

TEST_CASE(minimizeUpdatesWorkspaceRules) {
    SMinimizeScope scope;
    configure("^never-matches$");
    OK(getFromSocket("/eval hl.config({ general = { border_size = 8 } })"));
    OK(getFromSocket("/eval hl.window_rule({ match = { workspace = 'w[tv1]' }, border_size = 0 })"));
    SPAWN_KITTY("lerp-mu-a");
    SPAWN_KITTY("lerp-mu-b");
    EXPECT(clientField("lerp-mu-a", "floating"), "0");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mu-a' })"));
    Tests::sync();
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "8");

    minimize("lerp-mu-b", "set");
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "0");

    minimize("lerp-mu-b", "unset");
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lerp-mu-a' })"));
    Tests::sync();
    EXPECT_CONTAINS(getFromSocket("/getprop active border_size"), "8");
}

TEST_CASE(minimizePluginTakesOver) {
    SMinimizeScope scope;
    configure("^lerp-mp$");
    minimizeAnimations();
    SPAWN_KITTY("lerp-mp");
    const auto B = windowBox("lerp-mp");

    OK(getFromSocket("/eval hl.plugin.test.set_minimize_takeover(true)"));
    minimize("lerp-mp", "set");
    EXPECT(clientField("lerp-mp", "minimized"), "1");
    OK(getFromSocket("/eval hl.plugin.test.expect_minimize_snapshot_seen(true)"));
    OK(ghost("lerp-mp"));
    minimize("lerp-mp", "unset");
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lerp-mp', {}, {}, {}, {}, false)", B.x, B.y, B.w, B.h)));
    OK(getFromSocket("/eval hl.plugin.test.set_minimize_takeover(false)"));

    minimize("lerp-mp", "set");
    OK(getFromSocket("/eval hl.plugin.test.expect_minimize_snapshot_seen(true)"));
    OK(fallbackGhost("lerp-mp", true));
}

TEST_CASE(minimizeCloseAndWorkspaceSwitchMidFlight) {
    SMinimizeScope scope;
    configure("^lerp-mc-[ab]$");
    minimizeAnimations();
    SPAWN_KITTY("lerp-mc-a", {"-o", "confirm_os_window_close=0"});
    SPAWN_KITTY("lerp-mc-b", {"-o", "confirm_os_window_close=0"});

    minimize("lerp-mc-a", "set");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    OK(getFromSocket("/dispatch hl.dsp.window.close({ window = 'class:lerp-mc-a' })"));
    for (int i = 0; i < 30 && clientField("lerp-mc-a", "mapped") != "no such window"; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT(clientField("lerp-mc-a", "mapped"), "no such window");

    minimize("lerp-mc-b", "set");
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '2' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(3800));
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '1' })"));
    Tests::sync();
    EXPECT(clientField("lerp-mc-b", "minimized"), "1");
    OK(ghost("lerp-mc-b"));
    minimize("lerp-mc-b", "unset");
    EXPECT(clientField("lerp-mc-b", "minimized"), "0");
}
