#include <chrono>
#include <thread>

#include <hyprutils/utils/ScopeGuard.hpp>

#include "../../shared.hpp"
#include "../../hyprctlCompat.hpp"
#include "../shared.hpp"
#include "tests.hpp"

// every intermediate box of a move/resize drag goes through the floating algorithm
// a dragged window stays reachable at the top, a resize stops at the max size hint
TEST_CASE(floatingDragRoutesIntermediateGeometry) {
    using Hyprutils::Utils::CScopeGuard;
    CScopeGuard cleanup = {[&] {
        getFromSocket("/eval hl.plugin.test.click(272, 0); hl.plugin.test.click(273, 0)");
        Tests::killAllWindows();
        getFromSocket("/reload");
    }};

    OK(getFromSocket("/eval hl.config({ binds = { drag_threshold = 0 } })"));
    OK(getFromSocket("/eval hl.window_rule({ match = { class = 'drag-route' }, float = true, min_size = '200 150', max_size = '700 500' })"));
    OK(getFromSocket("r/eval hl.unbind('SUPER + mouse:272')"));
    OK(getFromSocket("r/eval hl.bind('mouse:272', hl.dsp.window.drag(), { mouse = true })"));
    OK(getFromSocket("r/eval hl.unbind('SUPER + mouse:273')"));
    OK(getFromSocket("r/eval hl.bind('mouse:273', hl.dsp.window.resize(), { mouse = true })"));
    SPAWN_KITTY("drag-route");
    ASSERT(Tests::windowCount(), 1);
    OK(getFromSocket("/dispatch hl.dsp.focus({ window = 'class:drag-route' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 400, y = 300, window = 'class:drag-route' })"));
    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 200, y = 300, window = 'class:drag-route' })"));

    // The grab is hit-tested against the animated geometry: let the move/resize settle first.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    // Grab 250px below the window's top, then pull the pointer to y = 60: unconstrained the window would sit at y = -190.
    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 300, y = 550 })"));
    OK(getFromSocket("/eval hl.plugin.test.click(272, 1)"));
    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 400, y = 60 })"));
    // before release: the box is constrained during the drag, not only when it ends
    const auto MOVED = getFromSocket("/activewindow");
    OK(getFromSocket("/eval hl.plugin.test.click(272, 0)"));
    const auto POS = Tests::getAttribute(MOVED, "at");
    EXPECT(std::stod(POS.substr(POS.find(',') + 1)) >= 0, true);

    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 200, y = 200, window = 'class:drag-route' })"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 550, y = 450 })"));
    OK(getFromSocket("/eval hl.plugin.test.click(273, 1)"));
    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 1200, y = 900 })"));
    ASSERT_CONTAINS(getFromSocket("/activewindow"), "size: 700,500");
    OK(getFromSocket("/eval hl.plugin.test.click(273, 0)"));
}
