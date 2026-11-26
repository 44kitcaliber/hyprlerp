// floating layout: first-map placement, remembered size, constraints, work-area refit, floating maximize
#include "../shared.hpp"
#include "../../hyprctlCompat.hpp"
#include "tests.hpp"

#include <hyprutils/utils/ScopeGuard.hpp>

#include <chrono>
#include <cmath>
#include <format>
#include <sstream>
#include <thread>
#include <tuple>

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

    // Hit-tests and geometry use animated state: let animations settle first.
    SBox windowBox(const std::string& klass) {
        getFromSocket(std::format("/dispatch hl.dsp.focus({{ window = 'class:{}' }})", klass));
        Tests::sync();
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        const auto W = getFromSocket("/activewindow");
        return parseBox(Tests::getAttribute(W, "at"), Tests::getAttribute(W, "size"));
    }

    bool overlaps(const SBox& a, const SBox& b) {
        return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
    }

    // Monitor box of the workspace the tests run on (no reservations after configure()).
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
        // First line: "Monitor NAME (ID n):" then "1920x1080@60.0000 at 0x0"
        const auto AT = BLOCK.find(" at ");
        std::istringstream(BLOCK.substr(AT + 4)) >> b.x >> c >> b.y;
        const auto RES = BLOCK.find('\n') + 1;
        std::istringstream(BLOCK.substr(RES)) >> b.w >> c >> b.h;
        return b;
    }

    // One field of one window in `hyprctl clients`, by class.
    std::string clientField(const std::string& klass, const std::string& field) {
        const auto ALL = getFromSocket("/clients");
        const auto P   = ALL.find("class: " + klass + "\n");
        if (P == std::string::npos)
            return "no such window";
        const auto START = ALL.rfind("Window ", P);
        const auto BLOCK = ALL.substr(START, ALL.find("\n\n", P) - START);
        return Tests::getAttribute(BLOCK, field);
    }

    struct SLumeScope {
        Hyprutils::Utils::CScopeGuard guard = {[] {
            Tests::killAllWindows();
            getFromSocket("/dispatch hl.dsp.focus({ workspace = '1' })");
            getFromSocket("/reload");
        }};
    };

    // 30% caps (so several windows fit), no reservations, float rule for klassRegex.
    bool configure(const std::string& placement, const std::string& klassRegex) {
        getFromSocket("/dispatch hl.dsp.focus({ workspace = '1' })");
        getFromSocket(std::format("/eval hl.monitor({{ output = '{}', reserved = {{ top = 0, right = 0, bottom = 0, left = 0 }} }})", monitorName()));
        getFromSocket(std::format("/eval hl.config({{ general = {{ floating_placement = '{}', floating_width_cap = 0.3, floating_height_cap = 0.3 }} }})", placement));
        getFromSocket(std::format("/eval hl.window_rule({{ match = {{ class = '{}' }}, float = true }})", klassRegex));
        Tests::sync();
        return true;
    }

    // floating layout with the left button bound to a window drag. placeWindow() sets the spawned window to 500x400 at (600,300).
    void configureDrag(const std::string& klass) {
        configure("center", "^" + klass + "$");
        getFromSocket("/eval hl.config({ binds = { drag_threshold = 0 } })");
        getFromSocket("r/eval hl.unbind('SUPER + mouse:272')");
        getFromSocket("r/eval hl.bind('mouse:272', hl.dsp.window.drag(), { mouse = true })");
        Tests::sync();
    }

    void placeWindow(const std::string& klass) {
        getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ x = 500, y = 400, window = 'class:{}' }})", klass));
        getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = 600, y = 300, window = 'class:{}' }})", klass));
    }

    void cursorTo(double x, double y) {
        getFromSocket(std::format("/dispatch hl.dsp.cursor.move({{ x = {}, y = {} }})", std::lround(x), std::lround(y)));
    }

    void press() {
        getFromSocket("/eval hl.plugin.test.click(272, 1)");
    }

    void release() {
        getFromSocket("/eval hl.plugin.test.click(272, 0)");
    }

    // Grab the window at its center, drag to (x, y), release; return its settled box.
    SBox dragWindow(const std::string& klass, double x, double y) {
        const auto B = windowBox(klass);
        NLog::log("{}drag start box {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h);
        cursorTo(B.x + B.w / 2, B.y + B.h / 2);
        press();
        cursorTo(x, y);
        release();
        return windowBox(klass);
    }

    struct SDragScope {
        SLumeScope scope;
        ~SDragScope() {
            release();
        }
    };

    bool fillsWorkArea(const SBox& b, const SBox& M) {
        return b.x >= M.x && b.y >= M.y && b.w >= M.w - 16 && b.h >= M.h - 16 && b.x + b.w <= M.x + M.w && b.y + b.h <= M.y + M.h;
    }

    struct SOutputScope {
        std::string name;
        ~SOutputScope() {
            getFromSocket(std::format("/output remove {}", name));
        }
    };
}

TEST_CASE(floatingPlacementCenter) {
    SLumeScope scope;
    configure("center", "^lume-center$");
    SPAWN_KITTY("lume-center");

    const auto M = monitorBox();
    const auto B = windowBox("lume-center");
    NLog::log("{}center box {},{} {}x{} on {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h, M.x, M.y, M.w, M.h);

    // The 30% caps bound the size (a client may ask for less).
    EXPECT(B.w <= M.w * 0.3 + 1 && B.h <= M.h * 0.3 + 1, true);
    EXPECT(near(B.x + B.w / 2, M.x + M.w / 2), true);
    EXPECT(near(B.y + B.h / 2, M.y + M.h / 2), true);
}

TEST_CASE(floatingPlacementSmartAvoidsOverlap) {
    SLumeScope scope;
    configure("smart", "^lume-smart$");
    SPAWN_KITTY("lume-smart");
    const auto FIRST = windowBox("lume-smart");
    SPAWN_KITTY("lume-smart");
    Tests::sync();

    // Both windows share a class: address the second by its distinct position.
    const auto CLIENTS = getFromSocket("/clients");
    EXPECT(Tests::countOccurrences(CLIENTS, "class: lume-smart"), 2);

    // The newest window is focused on map.
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const auto W      = getFromSocket("/activewindow");
    const auto SECOND = parseBox(Tests::getAttribute(W, "at"), Tests::getAttribute(W, "size"));
    NLog::log("{}smart first {},{} {}x{} second {},{} {}x{}", Colors::YELLOW, FIRST.x, FIRST.y, FIRST.w, FIRST.h, SECOND.x, SECOND.y, SECOND.w, SECOND.h);

    EXPECT(overlaps(FIRST, SECOND), false);
}

TEST_CASE(floatingPlacementCascade) {
    SLumeScope scope;
    configure("cascade", "^lume-cascade$");
    SPAWN_KITTY("lume-cascade");
    const auto FIRST = windowBox("lume-cascade");
    SPAWN_KITTY("lume-cascade");
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const auto W      = getFromSocket("/activewindow");
    const auto SECOND = parseBox(Tests::getAttribute(W, "at"), Tests::getAttribute(W, "size"));
    NLog::log("{}cascade first {},{} second {},{}", Colors::YELLOW, FIRST.x, FIRST.y, SECOND.x, SECOND.y);

    EXPECT(near(SECOND.x - FIRST.x, 32, 1), true);
    EXPECT(near(SECOND.y - FIRST.y, 32, 1), true);
    EXPECT(near(SECOND.w, FIRST.w, 1) && near(SECOND.h, FIRST.h, 1), true);
}

// XDG_STATE_HOME is pointed at a temp dir by hyprtester's launcher: the real state dir is never written.
TEST_CASE(floatingRememberedSize) {
    SLumeScope scope;
    configure("center", "^lume-remember$");
    SPAWN_KITTY("lume-remember");
    const auto DEFAULT = windowBox("lume-remember");
    EXPECT(near(DEFAULT.w, 576, 3), true);

    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 700, y = 500, window = 'class:lume-remember' })"));
    Tests::sync();
    const auto RESIZED = windowBox("lume-remember");
    EXPECT(near(RESIZED.w, 700) && near(RESIZED.h, 500), true);

    Tests::killAllWindows();
    Tests::sync();
    SPAWN_KITTY("lume-remember");
    const auto REOPENED = windowBox("lume-remember");
    NLog::log("{}remembered {}x{}", Colors::YELLOW, REOPENED.w, REOPENED.h);
    EXPECT(near(REOPENED.w, 700) && near(REOPENED.h, 500), true);
}

TEST_CASE(floatingMaximizeRestoresGeometry) {
    SLumeScope scope;
    configure("center", "^lume-max-[ab]$");
    SPAWN_KITTY("lume-max-a");
    SPAWN_KITTY("lume-max-b");

    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 500, y = 400, window = 'class:lume-max-a' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 100, y = 120, window = 'class:lume-max-a' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 800, y = 300, window = 'class:lume-max-b' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 900, y = 500, window = 'class:lume-max-b' })"));
    Tests::sync();
    const auto A0 = windowBox("lume-max-a");
    const auto B0 = windowBox("lume-max-b");
    NLog::log("{}A {},{} {}x{}  B {},{} {}x{}", Colors::YELLOW, A0.x, A0.y, A0.w, A0.h, B0.x, B0.y, B0.w, B0.h);
    EXPECT(sameBox(A0, B0), false);

    const auto M = monitorBox();
    for (const auto* c : {"lume-max-a", "lume-max-b"})
        OK(getFromSocket(std::format("/dispatch hl.dsp.window.fullscreen({{ mode = 'maximized', action = 'set', window = 'class:{}' }})", c)));

    const auto A1 = windowBox("lume-max-a");
    const auto B1 = windowBox("lume-max-b");
    NLog::log("{}maximized A {},{} {}x{} monitor {},{} {}x{}", Colors::YELLOW, A1.x, A1.y, A1.w, A1.h, M.x, M.y, M.w, M.h);
    // The work area minus the border inset: both windows fill it, each on its own.
    EXPECT(fillsWorkArea(A1, M), true);
    EXPECT(fillsWorkArea(B1, M), true);

    for (const auto* c : {"lume-max-a", "lume-max-b"})
        OK(getFromSocket(std::format("/dispatch hl.dsp.window.fullscreen({{ mode = 'maximized', action = 'unset', window = 'class:{}' }})", c)));

    const auto A2 = windowBox("lume-max-a");
    const auto B2 = windowBox("lume-max-b");
    NLog::log("{}restored A {},{} {}x{}  B {},{} {}x{}", Colors::YELLOW, A2.x, A2.y, A2.w, A2.h, B2.x, B2.y, B2.w, B2.h);
    EXPECT(sameBox(A2, A0), true);
    EXPECT(sameBox(B2, B0), true);
}

TEST_CASE(floatingSnapToEdge) {
    SDragScope scope;
    configureDrag("lume-snap");
    SPAWN_KITTY("lume-snap");
    placeWindow("lume-snap");
    const auto M = monitorBox();

    // Grab at the center (250px in): a pointer at x=259 would leave the window ~9px off the monitor edge (inside the 10px snap gap).
    const auto B = dragWindow("lume-snap", 259, 600);
    NLog::log("{}snap box {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h);
    // The snapped border sits on the monitor edge; the window proper is one border (2px) in.
    EXPECT(near(B.x, M.x + 2, 1), true);
    EXPECT(near(B.w, 500), true);
}

TEST_CASE(floatingEdgeTileHalf) {
    SDragScope scope;
    configureDrag("lume-half");
    SPAWN_KITTY("lume-half");
    placeWindow("lume-half");
    const auto M = monitorBox();

    const auto L = dragWindow("lume-half", M.x + 1, M.y + M.h / 2);
    NLog::log("{}left half {},{} {}x{}", Colors::YELLOW, L.x, L.y, L.w, L.h);
    EXPECT(near(L.x, M.x, 3) && near(L.y, M.y, 3), true);
    EXPECT(near(L.w, M.w / 2, 3) && near(L.h, M.h, 3), true);

    // Tiled once; drag it from the left half to the right edge.
    const auto R = dragWindow("lume-half", M.x + M.w - 2, M.y + M.h / 2);
    NLog::log("{}right half {},{} {}x{}", Colors::YELLOW, R.x, R.y, R.w, R.h);
    EXPECT(near(R.x, M.x + M.w / 2, 3) && near(R.y, M.y, 3), true);
    EXPECT(near(R.w, M.w / 2, 3) && near(R.h, M.h, 3), true);
}

TEST_CASE(floatingEdgeTileQuarter) {
    SDragScope scope;
    configureDrag("lume-quarter");
    SPAWN_KITTY("lume-quarter");
    placeWindow("lume-quarter");
    const auto M = monitorBox();

    const auto TL = dragWindow("lume-quarter", M.x + 1, M.y + 1);
    NLog::log("{}top-left {},{} {}x{}", Colors::YELLOW, TL.x, TL.y, TL.w, TL.h);
    EXPECT(near(TL.x, M.x, 3) && near(TL.y, M.y, 3) && near(TL.w, M.w / 2, 3) && near(TL.h, M.h / 2, 3), true);

    const auto BR = dragWindow("lume-quarter", M.x + M.w - 2, M.y + M.h - 2);
    NLog::log("{}bottom-right {},{} {}x{}", Colors::YELLOW, BR.x, BR.y, BR.w, BR.h);
    EXPECT(near(BR.x, M.x + M.w / 2, 3) && near(BR.y, M.y + M.h / 2, 3) && near(BR.w, M.w / 2, 3) && near(BR.h, M.h / 2, 3), true);
}

TEST_CASE(floatingEdgeTileTopMaximizes) {
    SDragScope scope;
    configureDrag("lume-top");
    SPAWN_KITTY("lume-top");
    placeWindow("lume-top");
    const auto M  = monitorBox();
    const auto B0 = windowBox("lume-top");

    const auto B = dragWindow("lume-top", M.x + M.w / 2, M.y + 1);
    NLog::log("{}top maximize {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h);
    EXPECT(fillsWorkArea(B, M), true);
    ASSERT_CONTAINS(getFromSocket("/activewindow"), "fullscreen: 1");

    // Un-maximizing returns to the box the drag started from.
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'unset', window = 'class:lume-top' })"));
    const auto B1 = windowBox("lume-top");
    NLog::log("{}top restore {},{} {}x{} vs {},{} {}x{}", Colors::YELLOW, B1.x, B1.y, B1.w, B1.h, B0.x, B0.y, B0.w, B0.h);
    EXPECT(sameBox(B1, B0), true);
}

TEST_CASE(floatingEdgeTileRestoreOnDrag) {
    SDragScope scope;
    configureDrag("lume-restore");
    SPAWN_KITTY("lume-restore");
    placeWindow("lume-restore");
    const auto M = monitorBox();

    const auto L = dragWindow("lume-restore", M.x + 1, M.y + M.h / 2);
    EXPECT(near(L.w, M.w / 2, 3), true);

    // Grab the tiled window 1/4 across and drag away: it returns to 500x400 with the pointer at the same proportion.
    const double GX = L.x + L.w / 4, GY = L.y + L.h / 2;
    cursorTo(GX, GY);
    press();
    cursorTo(800, 500);
    release();
    const auto B = windowBox("lume-restore");
    NLog::log("{}restored {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h);
    EXPECT(near(B.w, 500, 3) && near(B.h, 400, 3), true);
    EXPECT(near(800 - B.x, B.w / 4, 6), true);
    EXPECT(near(500 - B.y, B.h / 2, 6), true);
}

// the edge-tile restore record must not outlive the window's stay on a workspace
// edge-tiled, sent away and brought back is a plain float: a work-area change must not refit it
TEST_CASE(floatingEdgeTileRecordDroppedOnWorkspaceMove) {
    SDragScope scope;
    configureDrag("lume-tilemove");
    SPAWN_KITTY("lume-tilemove");
    placeWindow("lume-tilemove");
    const auto M = monitorBox();

    const auto L = dragWindow("lume-tilemove", M.x + 1, M.y + M.h / 2);
    EXPECT(near(L.w, M.w / 2, 3), true);

    OK(getFromSocket("/dispatch hl.dsp.window.move({ workspace = '2', follow = false, window = 'class:lume-tilemove' })"));
    Tests::sync();
    OK(getFromSocket("/dispatch hl.dsp.window.move({ workspace = '1', follow = false, window = 'class:lume-tilemove' })"));
    Tests::sync();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    // Reserve 200px on the left: a stale tile record would refit the window to half of the new work area.
    OK(getFromSocket(std::format("/eval hl.monitor({{ output = '{}', reserved = {{ top = 0, right = 0, bottom = 0, left = 200 }} }})", monitorName())));
    Tests::sync();
    const auto B = windowBox("lume-tilemove");
    NLog::log("{}after reserve {},{} {}x{} (was {}x{})", Colors::YELLOW, B.x, B.y, B.w, B.h, L.w, L.h);
    EXPECT(near(B.w, L.w, 3), true);
}

TEST_CASE(floatingEdgeTilePreview) {
    SDragScope scope;
    configureDrag("lume-preview");
    SPAWN_KITTY("lume-preview");
    placeWindow("lume-preview");
    const auto M = monitorBox();
    const auto B = windowBox("lume-preview");

    cursorTo(B.x + B.w / 2, B.y + B.h / 2);
    press();
    cursorTo(M.x + M.w / 2, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview(false)")); // not near an edge
    cursorTo(M.x + 1, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview(true)"));
    cursorTo(M.x + M.w / 2, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview(false)")); // leaving the zone clears it
    cursorTo(M.x + M.w - 2, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview(true)"));
    release();
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview(false)")); // gone after release
}

// edge tiling is animated: the preview fades and slides, the window glides into the zone
TEST_CASE(floatingEdgeTilePreviewAnimates) {
    SDragScope scope;
    configureDrag("lume-pvanim");
    getFromSocket("/eval hl.config({ animations = { enabled = true } })"); // the test config disables them; the scope's /reload restores that
    SPAWN_KITTY("lume-pvanim");
    placeWindow("lume-pvanim");
    const auto M = monitorBox();
    const auto B = windowBox("lume-pvanim");

    cursorTo(B.x + B.w / 2, B.y + B.h / 2);
    press();
    cursorTo(M.x + M.w / 2, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(0, false)"));

    // Entering the left zone: alpha heads for 1, and the box grows from the window's own box (so it is mid-flight).
    cursorTo(M.x + 1, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(1, false)"));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_edge_tile_preview_box({}, {}, {}, {}, true)", M.x, M.y, M.w / 2, M.h)));
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(1, true)"));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_edge_tile_preview_box({}, {}, {}, {}, false)", M.x, M.y, M.w / 2, M.h)));

    // Moving to the right zone slides the box rather than hiding and re-showing it.
    cursorTo(M.x + M.w - 2, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(1, true)"));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_edge_tile_preview_box({}, {}, {}, {}, true)", M.x + M.w / 2, M.y, M.w / 2, M.h)));

    // Leaving fades out: still drawn at first, gone once alpha reaches 0.
    cursorTo(M.x + M.w / 2, M.y + M.h / 2);
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(0, true)"));
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(0, false)"));
    release();
}

TEST_CASE(floatingEdgeTileWindowAnimates) {
    SDragScope scope;
    configureDrag("lume-winanim");
    getFromSocket("/eval hl.config({ animations = { enabled = true } })");
    SPAWN_KITTY("lume-winanim");
    placeWindow("lume-winanim");
    const auto M = monitorBox();
    const auto B = windowBox("lume-winanim");

    cursorTo(B.x + B.w / 2, B.y + B.h / 2);
    press();
    cursorTo(M.x + 1, M.y + M.h / 2);
    std::this_thread::sleep_for(std::chrono::milliseconds(1200)); // the preview is fully shown
    release();
    // Released over the zone: the goal is the zone at once, the window itself is still on its way there.
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-winanim', {}, {}, {}, {}, true)", M.x, M.y, M.w / 2, M.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(0, true)"));
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-winanim', {}, {}, {}, {}, false)", M.x, M.y, M.w / 2, M.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(0, false)"));

    // Dragging the tiled window away restores it, gliding back out rather than jumping.
    const auto L = windowBox("lume-winanim");
    cursorTo(L.x + L.w / 4, L.y + L.h / 2);
    press();
    cursorTo(800, 500);
    release();
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    const auto R = windowBox("lume-winanim");
    EXPECT(near(R.w, 500, 3) && near(R.h, 400, 3), true);
}

TEST_CASE(floatingEdgeTileAnimationsDisabled) {
    SDragScope scope;
    configureDrag("lume-noanim");
    getFromSocket("/eval hl.config({ animations = { enabled = false } })");
    SPAWN_KITTY("lume-noanim");
    placeWindow("lume-noanim");
    const auto M = monitorBox();
    const auto B = windowBox("lume-noanim");

    cursorTo(B.x + B.w / 2, B.y + B.h / 2);
    press();
    cursorTo(M.x + 1, M.y + M.h / 2);
    release();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    // Instant: no glide, no fade.
    OK(getFromSocket(std::format("/eval hl.plugin.test.expect_window_animating_to('lume-noanim', {}, {}, {}, {}, false)", M.x, M.y, M.w / 2, M.h)));
    OK(getFromSocket("/eval hl.plugin.test.expect_edge_tile_preview_state(0, false)"));
}

// constraints on every floating geometry path
TEST_CASE(floatingKeepOnScreen) {
    SLumeScope scope;
    configure("center", "^lume-keep$");
    SPAWN_KITTY("lume-keep");
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 500, y = 400, window = 'class:lume-keep' })"));
    const auto M = monitorBox();

    const auto move = [&](int x, int y) -> SBox {
        getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:lume-keep' }})", x, y));
        return windowBox("lume-keep");
    };

    // Far off to the left: at least the 48px grab strip stays inside.
    auto B = move(-5000, 300);
    NLog::log("{}off left {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h);
    EXPECT(B.x + B.w >= M.x + 48 - 2, true);
    // Far off to the right.
    B = move(9000, 300);
    EXPECT(B.x <= M.x + M.w - 48 + 2, true);
    // Above the work area: the title bar must stay reachable.
    B = move(600, -800);
    EXPECT(B.y >= M.y - 2, true);
    // Far below.
    B = move(600, 9000);
    EXPECT(B.y <= M.y + M.h - 32 + 2, true);
    // A window already reachable is left alone (partially off-screen is allowed).
    B = move(M.x + M.w - 200, 300);
    EXPECT(near(B.x, M.x + M.w - 200, 2), true);
}

TEST_CASE(floatingSizeHintsRespected) {
    SLumeScope scope;
    configure("center", "^lume-hint$");
    OK(getFromSocket("/eval hl.window_rule({ match = { class = '^lume-hint$' }, min_size = '400 300', max_size = '700 500' })"));
    SPAWN_KITTY("lume-hint");

    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 100, y = 100, window = 'class:lume-hint' })"));
    auto B = windowBox("lume-hint");
    NLog::log("{}below min {}x{}", Colors::YELLOW, B.w, B.h);
    EXPECT(B.w >= 398 && B.h >= 298, true);

    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 3000, y = 3000, window = 'class:lume-hint' })"));
    B = windowBox("lume-hint");
    NLog::log("{}above max {}x{}", Colors::YELLOW, B.w, B.h);
    EXPECT(B.w <= 702 && B.h <= 502, true);
}

TEST_CASE(floatingEdgeTileRespectsMaxSize) {
    SDragScope scope;
    configureDrag("lume-maxz");
    OK(getFromSocket("/eval hl.window_rule({ match = { class = '^lume-maxz$' }, min_size = '200 150', max_size = '700 500' })"));
    SPAWN_KITTY("lume-maxz");
    placeWindow("lume-maxz");
    const auto M  = monitorBox();
    const auto B0 = windowBox("lume-maxz");

    // The half and the maximized box are larger than the window's maximum: it is not tiled or maximized.
    const auto L = dragWindow("lume-maxz", M.x + 1, M.y + M.h / 2);
    NLog::log("{}left edge with max hint {},{} {}x{}", Colors::YELLOW, L.x, L.y, L.w, L.h);
    EXPECT(L.w <= 702 && L.h <= 502, true);
    const auto T = dragWindow("lume-maxz", M.x + M.w / 2, M.y + 1);
    EXPECT(T.w <= 702 && T.h <= 502, true);
    EXPECT(getFromSocket("/activewindow").contains("fullscreen: 1"), false);
    (void)B0;
}

// A floating window with a maximum size smaller than the work area cannot be maximized (mutter: can_maximize),
// the same rule drag-to-top follows. A window without such a hint maximizes.
TEST_CASE(floatingMaximizeRespectsMaxSize) {
    SLumeScope scope;
    configure("center", "^lume-mm-[ab]$");
    OK(getFromSocket("/eval hl.window_rule({ match = { class = '^lume-mm-a$' }, min_size = '200 150', max_size = '700 500' })"));
    SPAWN_KITTY("lume-mm-a");
    SPAWN_KITTY("lume-mm-b");
    const auto M  = monitorBox();
    const auto AT = clientField("lume-mm-a", "at");

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lume-mm-a' })"));
    Tests::sync();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    EXPECT(clientField("lume-mm-a", "fullscreen"), "0");
    EXPECT(clientField("lume-mm-a", "at"), AT);
    const auto A = parseBox(clientField("lume-mm-a", "at"), clientField("lume-mm-a", "size"));
    EXPECT(A.w <= 702 && A.h <= 502, true);

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lume-mm-b' })"));
    Tests::sync();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    EXPECT(clientField("lume-mm-b", "fullscreen"), "1");
    EXPECT(fillsWorkArea(parseBox(clientField("lume-mm-b", "at"), clientField("lume-mm-b", "size")), M), true);
}

// A size hint/min-size change applied after map resizes the window around its center; under lume the result goes
// through the layout, so a window at the top edge that grows is not pushed above the work area.
TEST_CASE(floatingClientResizeRespectsConstraints) {
    SLumeScope scope;
    configure("center", "^lume-cr$");
    SPAWN_KITTY("lume-cr");
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 400, y = 300, window = 'class:lume-cr' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 300, y = 0, window = 'class:lume-cr' })"));
    const auto M  = monitorBox();
    const auto B0 = windowBox("lume-cr");
    EXPECT(near(B0.y, M.y, 2), true);

    OK(getFromSocket("/dispatch hl.dsp.window.set_prop({ window = 'class:lume-cr', prop = 'min_size', value = '400 700' })"));
    Tests::sync();
    const auto B = windowBox("lume-cr");
    NLog::log("{}after min_size {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h);
    EXPECT(B.h >= 698, true);
    EXPECT(B.y >= M.y - 2, true); // the grown window's title bar did not move off the work area
}

// An explicit size/move rule is the user's word: lume's placement must not override it.
TEST_CASE(floatingRuleWinsOverPlacement) {
    SLumeScope scope;
    configure("smart", "^never-matches$");
    OK(getFromSocket("/eval hl.window_rule({ match = { class = '^lume-rule$' }, float = true, size = {500, 350}, move = {123, 211} })"));
    SPAWN_KITTY("lume-rule");
    const auto B = windowBox("lume-rule");
    NLog::log("{}rule box {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h);
    EXPECT(sameBox(B, SBox{123, 211, 500, 350}), true);
}

// Leaving maximize re-enters the layout: a box the window's (new) max size forbids is constrained on restore.
TEST_CASE(floatingRestoreFromFullscreenGoesThroughLayout) {
    SLumeScope scope;
    configure("center", "^lume-rf$");
    SPAWN_KITTY("lume-rf");
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 900, y = 600, window = 'class:lume-rf' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 200, y = 150, window = 'class:lume-rf' })"));
    const auto B0 = windowBox("lume-rf");

    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lume-rf' })"));
    Tests::sync();
    // while maximized the window gains a max size smaller than its pre-maximize box
    OK(getFromSocket("/dispatch hl.dsp.window.set_prop({ window = 'class:lume-rf', prop = 'max_size', value = '600 400' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'unset', window = 'class:lume-rf' })"));
    Tests::sync();
    const auto B = windowBox("lume-rf");
    NLog::log("{}before {},{} {}x{}  restored {},{} {}x{}", Colors::YELLOW, B0.x, B0.y, B0.w, B0.h, B.x, B.y, B.w, B.h);
    EXPECT(B.w <= 602 && B.h <= 402, true);
}

TEST_CASE(floatingHotplugMovesFloats) {
    SLumeScope scope;
    configure("center", "^lume-hp$");
    const auto M = monitorBox();

    // A monitor larger than the main one, to its right, hosting its own workspace.
    SOutputScope out{"LUME-HP"};
    getFromSocket("/output remove LUME-HP");
    OK(getFromSocket("/eval hl.monitor({ output = 'LUME-HP', mode = '3000x1800@60', position = '5000x0', scale = '1' })"));
    OK(getFromSocket("/output create headless LUME-HP"));
    OK(getFromSocket("/eval hl.workspace_rule({ workspace = 'name:lume-hp', monitor = 'LUME-HP' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ monitor = 'LUME-HP' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = 'name:lume-hp' })"));
    Tests::sync();

    SPAWN_KITTY("lume-hp");
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 2000, y = 1500, window = 'class:lume-hp' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 6000, y = 200, window = 'class:lume-hp' })"));
    const auto B0 = windowBox("lume-hp");
    NLog::log("{}on big monitor {},{} {}x{}", Colors::YELLOW, B0.x, B0.y, B0.w, B0.h);
    EXPECT(near(B0.w, 2000, 3), true);

    getFromSocket("/output remove LUME-HP");
    out.name = "LUME-HP-GONE";
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    Tests::sync();

    const auto B = windowBox("lume-hp");
    NLog::log("{}after hot-plug {},{} {}x{} on main {},{} {}x{}", Colors::YELLOW, B.x, B.y, B.w, B.h, M.x, M.y, M.w, M.h);
    // On the remaining monitor, inside its work area, size clamped to it.
    EXPECT(B.x >= M.x - 1 && B.y >= M.y - 1 && B.x + B.w <= M.x + M.w + 1 && B.y + B.h <= M.y + M.h + 1, true);
    EXPECT(B.w <= M.w + 1 && B.h <= M.h + 1, true);
}

TEST_CASE(floatingWorkAreaChangeRefitsTiled) {
    SDragScope scope;
    configureDrag("lume-wa-[tm]");
    const auto M = monitorBox();

    // One window edge-tiled to the left half, the other floating-maximized.
    SPAWN_KITTY("lume-wa-t");
    placeWindow("lume-wa-t");
    const auto L = dragWindow("lume-wa-t", M.x + 1, M.y + M.h / 2);
    EXPECT(near(L.w, M.w / 2, 3) && near(L.h, M.h, 3), true);

    SPAWN_KITTY("lume-wa-m");
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'maximized', action = 'set', window = 'class:lume-wa-m' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    // Reserve 60px at the top of the monitor: both follow the new work area.
    OK(getFromSocket(std::format("/eval hl.monitor({{ output = '{}', reserved = {{ top = 60, right = 0, bottom = 0, left = 0 }} }})", monitorName())));
    Tests::sync();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    const auto MAXED = windowBox("lume-wa-m");
    NLog::log("{}maximized after reserve {},{} {}x{}", Colors::YELLOW, MAXED.x, MAXED.y, MAXED.w, MAXED.h);
    EXPECT(MAXED.y >= M.y + 60 - 1, true);
    EXPECT(MAXED.y + MAXED.h <= M.y + M.h + 1 && MAXED.h >= M.h - 60 - 16, true);

    const auto TILED = windowBox("lume-wa-t");
    NLog::log("{}tiled after reserve {},{} {}x{}", Colors::YELLOW, TILED.x, TILED.y, TILED.w, TILED.h);
    EXPECT(TILED.y >= M.y + 60 - 1, true);
    EXPECT(near(TILED.w, M.w / 2, 3) && near(TILED.h, M.h - 60, 3), true);
}

// floats and tiles share one stacking order: click or dispatch focus raises, hover raises nothing
namespace {
    // follow_mouse 2: the window under the cursor takes focus, so /activewindow reports the topmost window at a point.
    void hoverFocus() {
        getFromSocket("/eval hl.config({ input = { follow_mouse = 2, float_switch_override_focus = 2 } })");
    }

    std::string topAt(double x, double y) {
        cursorTo(x, y);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        Tests::sync();
        return Tests::getAttribute(getFromSocket("/activewindow"), "class");
    }

    // Two overlapping floats: A at (600,300) 500x400, B at (800,400) 500x400 (mapped last, so on top). Overlap includes (950,550).
    void placeTwoFloats(const std::string& a, const std::string& b) {
        for (const auto& [k, x, y] : {std::tuple{a, 600, 300}, std::tuple{b, 800, 400}}) {
            getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ x = 500, y = 400, window = 'class:{}' }})", k));
            getFromSocket(std::format("/dispatch hl.dsp.window.move({{ x = {}, y = {}, window = 'class:{}' }})", x, y, k));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
    }
}

TEST_CASE(floatingRaiseOnClick) {
    SDragScope scope;
    configure("center", "^lume-rc-[ab]$");
    hoverFocus();
    SPAWN_KITTY("lume-rc-a");
    SPAWN_KITTY("lume-rc-b");
    placeTwoFloats("lume-rc-a", "lume-rc-b");

    EXPECT(topAt(950, 550), "lume-rc-b"); // B was mapped last
    EXPECT(topAt(650, 350), "lume-rc-a"); // A's exposed part
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    press();
    release();
    // A was clicked: it is above B where they overlap.
    EXPECT(topAt(950, 550), "lume-rc-a");
}

TEST_CASE(floatingRaiseOnFocusDispatch) {
    SDragScope scope;
    configure("center", "^lume-rd-[ab]$");
    hoverFocus();
    SPAWN_KITTY("lume-rd-a");
    SPAWN_KITTY("lume-rd-b");
    placeTwoFloats("lume-rd-a", "lume-rd-b");

    cursorTo(50, 50); // outside both
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:lume-rd-a' })"));
    Tests::sync();
    EXPECT(topAt(950, 550), "lume-rd-a");
}

TEST_CASE(floatingNoRaiseOnHover) {
    SDragScope scope;
    configure("center", "^lume-rh-[ab]$");
    hoverFocus();
    SPAWN_KITTY("lume-rh-a");
    SPAWN_KITTY("lume-rh-b");
    placeTwoFloats("lume-rh-a", "lume-rh-b");

    // Hovering A focuses it (follow mouse) but must not raise it.
    EXPECT(topAt(650, 350), "lume-rh-a");
    EXPECT(topAt(950, 550), "lume-rh-b");
}

TEST_CASE(floatingTiledClickedAboveFloat) {
    SDragScope scope;
    configure("center", "^lume-tf-float$");
    hoverFocus();
    SPAWN_KITTY("lume-tf-tiled"); // tiled: fills the work area
    SPAWN_KITTY("lume-tf-float");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));

    const auto   F  = windowBox("lume-tf-float");
    const double CX = F.x + F.w / 2, CY = F.y + F.h / 2;
    EXPECT(topAt(CX, CY), "lume-tf-float"); // a float sits above a tile by default

    EXPECT(topAt(30, 30), "lume-tf-tiled"); // outside the float
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    press();
    release();
    // The tile was clicked: it shares the stack with the float and is now above it.
    EXPECT(topAt(CX, CY), "lume-tf-tiled");
}
