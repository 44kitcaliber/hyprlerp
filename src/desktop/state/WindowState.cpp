#include "WindowState.hpp"
#include "../../event/EventBus.hpp"
#include "../../managers/fullscreen/FullscreenController.hpp"
#include "../../render/Renderer.hpp"
#include "../view/window/Window.hpp"
#include "../view/window/WindowFullscreenPolicy.hpp"
#include "../view/window/WindowGroupMembership.hpp"
#include "../view/window/WindowBackend.hpp"
#include "../view/Group.hpp"
#include "../view/window/WindowPresentation.hpp"

#include <algorithm>
#include <ranges>

using namespace Desktop;

CWindowState::CWindowState() {
    m_listeners.viewCreate = Event::bus()->m_events.view.create.listen([this](PHLVIEW view) {
        const auto WINDOW = View::CWindow::fromView(view);
        if (!WINDOW)
            return;

        m_windows.emplace_back(WINDOW);
    });
}

void CWindowState::removeSafe(PHLWINDOW w) {
    std::erase_if(m_windows, [&w](auto& el) { return !el || el == w; });
}

const std::vector<PHLWINDOW>& CWindowState::windows() const {
    return m_windows;
}

CWindowQuery CWindowState::query() const {
    return CWindowQuery{*this};
}

bool CWindowState::groupsLocked() const {
    return m_groupsLocked;
}

void CWindowState::setGroupsLocked(bool locked) {
    m_groupsLocked = locked;
}

void CWindowState::raise(PHLWINDOW w) {
    moveToZ(w, true);
}

void CWindowState::lower(PHLWINDOW w) {
    moveToZ(w, false);
}

static bool isOwnedByWindow(const PHLWINDOW& w, const PHLWINDOW& owner) {
    // a dialog, popup window or overlay belonging to the owner: transient chain or the same client process
    PHLWINDOW parent = w->backend().parent();
    for (int depth = 0; parent && depth < 16; ++depth, parent = parent->backend().parent()) {
        if (parent == owner)
            return true;
    }

    const auto OWNER_PID = owner->backend().pid();
    return OWNER_PID > 0 && w->backend().pid() == OWNER_PID;
}

size_t CWindowState::reclaimFullscreen(PHLWINDOW fsWindow) {
    if (!View::validMapped(fsWindow) || !fsWindow->m_workspace)
        return 0;

    const auto WORKSPACE = fsWindow->m_workspace;
    if (Fullscreen::controller()->getFullscreenWindow(WORKSPACE) != fsWindow || Fullscreen::controller()->layoutManagedFS(fsWindow))
        return 0;

    // only true fullscreen covers floating windows; maximized keeps them interactive
    if (Fullscreen::controller()->getFullscreenModes(fsWindow).internal != Fullscreen::FSMODE_FULLSCREEN)
        return 0;

    const auto FSGROUP = fsWindow->grouping().group();
    size_t     demoted = 0;

    for (auto const& w : m_windows) {
        if (!w || w == fsWindow || w->m_workspace != WORKSPACE || !w->mapped() || !w->isFloating())
            continue;

        if (!w->fullscreenPolicy().allowedOverFullscreen() || (w->m_state & View::WINDOW_STATE_PINNED))
            continue;

        if ((FSGROUP && FSGROUP->has(w)) || isOwnedByWindow(w, fsWindow))
            continue;

        w->fullscreenPolicy().setAllowedOverFullscreen(false);
        w->updateFullscreenInputState();
        *w->presentation().alpha(View::WINDOW_ALPHA_FULLSCREEN) = w->isBlockedByFullscreen() ? 0.F : 1.F;
        g_pHyprRenderer->damageWindow(w);
        ++demoted;
    }

    if (demoted > 0)
        LOG(Log::DEBUG, "reclaimFullscreen: demoted {} floating windows below {}", demoted, fsWindow);

    return demoted;
}

void CWindowState::moveToZ(PHLWINDOW w, bool top) {
    if (!View::validMapped(w) || m_windows.empty())
        return;

    w->fullscreenPolicy().setAllowedOverFullscreen(top);
    w->updateFullscreenInputState();
    *w->presentation().alpha(View::WINDOW_ALPHA_FULLSCREEN) = w->isBlockedByFullscreen() ? 0.F : 1.F;

    if (w == (top ? m_windows.back() : m_windows.front())) {
        const bool HAS_CHILD_BELOW = top &&
            std::ranges::any_of(m_windows, [&w](const auto& other) { return other && other != w && other->mapped() && !other->isHidden() && other->backend().parent() == w; });
        if (!HAS_CHILD_BELOW)
            return;
    }

    auto moveSingleToZ = [&](PHLWINDOW pw) -> void {
        if (top)
            moveToTop(pw);
        else
            moveToBottom(pw);

        if (pw->mapped())
            g_pHyprRenderer->damageMonitor(pw->m_monitor.lock());
    };

    // move transient stack together for both Wayland and X11
    std::vector<PHLWINDOW> toMove;

    auto                   collectStack = [&](PHLWINDOW pw, auto&& collectStack) -> void {
        if (top)
            toMove.emplace_back(pw);
        else
            toMove.insert(toMove.begin(), pw);

        for (auto const& other : m_windows) {
            if (!other)
                continue;

            if (other->mapped() && !other->isHidden() && other->backend().parent() == pw && other != pw && std::ranges::find(toMove, other) == toMove.end())
                collectStack(other, collectStack);
        }
    };

    collectStack(w, collectStack);
    for (auto const& it : toMove) {
        moveSingleToZ(it);
    }
}

void CWindowState::moveToTop(PHLWINDOW w) {
    if (!w || m_windows.empty() || m_windows.back() == w)
        return;

    for (auto it = m_windows.begin(); it != m_windows.end(); ++it) {
        if (*it != w)
            continue;

        std::rotate(it, it + 1, m_windows.end());
        return;
    }
}

void CWindowState::moveToBottom(PHLWINDOW w) {
    if (!w || m_windows.empty() || m_windows.front() == w)
        return;

    for (auto it = m_windows.rbegin(); it != m_windows.rend(); ++it) {
        if (*it != w)
            continue;

        std::rotate(it, it + 1, m_windows.rend());
        return;
    }
}

void CWindowState::clear() {
    m_windows.clear();
}

bool CWindowState::tiledAboveFloating(const std::vector<PHLWINDOW>& windows, const PHLWORKSPACE& ws) {
    if (!ws || Fullscreen::controller()->hasFullscreen(ws))
        return false;

    bool floatBelow = false;
    for (auto const& w : windows) {
        if (w->m_workspace != ws || !w->mapped() || w->isHidden() || (w->m_state & View::WINDOW_STATE_PINNED))
            continue;

        if (w->isFloating())
            floatBelow = true;
        else if (floatBelow)
            return true;
    }

    return false;
}

UP<CWindowState>& Desktop::windowState() {
    static UP<CWindowState> state = makeUnique<CWindowState>();
    return state;
}
