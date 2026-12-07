#include "FullscreenEdgeReveal.hpp"
#include "InputManager.hpp"
#include "../eventLoop/EventLoopManager.hpp"
#include "../eventLoop/EventLoopTimer.hpp"
#include "../fullscreen/FullscreenController.hpp"
#include "../SessionLockManager.hpp"
#include "../../config/ConfigValue.hpp"
#include "../../desktop/state/LayerState.hpp"
#include "../../desktop/state/ViewState.hpp"
#include "../../desktop/view/LayerSurface.hpp"
#include "../../helpers/time/Time.hpp"
#include "../../layout/LayoutManager.hpp"
#include "../../layout/supplementary/DragController.hpp"
#include "../../output/Monitor.hpp"
#include "../../protocols/InputCapture.hpp"
#include "../../protocols/LayerShell.hpp"
#include "../../protocols/core/Compositor.hpp"
#include "../../render/Renderer.hpp"
#include "../../state/MonitorState.hpp"

#include <algorithm>
#include <string_view>

using namespace Input;

// the pointer must be within this many pixels of the edge (the Dock hot zone is 2 px)
static constexpr double  EDGE_PX          = 2.0;
// how long the pointer may be off the revealed layer (and its menus) before it is hidden again
static constexpr int64_t CONCEAL_GRACE_MS = 300;
// while revealed, re-check this often so a menu closing without pointer motion still conceals
static constexpr int64_t POLL_MS = 100;

static int64_t nowMs() {
    return sc<int64_t>(Time::millis(Time::steadyNow()));
}

static wl_client* clientOf(const PHLLS& ls) {
    if (!ls || !ls->m_layerSurface || !ls->m_layerSurface->m_surface)
        return nullptr;

    return ls->m_layerSurface->m_surface->client();
}

// is name one of the comma-separated entries (surrounding spaces ignored)?
static bool namespaceListed(std::string_view list, std::string_view name) {
    while (!list.empty()) {
        const auto COMMA = list.find(',');
        auto       entry = list.substr(0, COMMA);
        list             = COMMA == std::string_view::npos ? std::string_view{} : list.substr(COMMA + 1);

        while (!entry.empty() && entry.front() == ' ')
            entry.remove_prefix(1);
        while (!entry.empty() && entry.back() == ' ')
            entry.remove_suffix(1);

        if (!entry.empty() && entry == name)
            return true;
    }

    return false;
}

CFullscreenEdgeReveal::CFullscreenEdgeReveal() = default;

CFullscreenEdgeReveal::~CFullscreenEdgeReveal() {
    if (m_timer && g_pEventLoopManager)
        g_pEventLoopManager->removeTimer(m_timer);
}

PHLLS CFullscreenEdgeReveal::revealedLayer() const {
    return m_revealed.lock();
}

void CFullscreenEdgeReveal::onPointerMotion(const Vector2D& delta) {
    evaluate(delta);
}

void CFullscreenEdgeReveal::onButton(bool pressed) {
    // a press anywhere restarts the gesture; a held button blocks it (see CEdgeRevealGesture)
    if (pressed && !m_revealed)
        m_gesture.reset();
}

void CFullscreenEdgeReveal::armTimer(int64_t inMs) {
    if (!g_pEventLoopManager)
        return;

    if (!m_timer) {
        m_timer = makeShared<CEventLoopTimer>(std::nullopt, [this](SP<CEventLoopTimer>, void*) { onTimer(); }, nullptr);
        g_pEventLoopManager->addTimer(m_timer);
    }

    m_timer->updateTimeout(std::chrono::milliseconds(std::max<int64_t>(inMs, 1)));
}

void CFullscreenEdgeReveal::onTimer() {
    evaluate({});
}

eEdgeRevealMode CFullscreenEdgeReveal::modeFor(eRevealEdge edge) {
    static auto PBOTTOM = CConfigValue<Config::INTEGER>("layers:fullscreen_edge_reveal_bottom");
    static auto PTOP    = CConfigValue<Config::INTEGER>("layers:fullscreen_edge_reveal_top");

    if (edge == REVEAL_EDGE_NONE)
        return EDGE_REVEAL_OFF;

    const auto VALUE = edge == REVEAL_EDGE_TOP ? *PTOP : *PBOTTOM;
    return sc<eEdgeRevealMode>(std::clamp<Config::INTEGER>(VALUE, EDGE_REVEAL_OFF, EDGE_REVEAL_DOUBLE_BUMP));
}

bool CFullscreenEdgeReveal::fullscreenActive(const PHLMONITOR& monitor) const {
    // true fullscreen only: a maximized window never hides top layers
    return monitor && Fullscreen::controller()->hasFullscreen(monitor, true);
}

bool CFullscreenEdgeReveal::gestureAllowed() const {
    if (g_pInputManager->isConstrained() || g_pInputManager->isLocked())
        return false; // pointer-locked or confined games are never interrupted

    if (g_pSessionLockManager->isSessionLocked() || PROTO::inputCapture->isCaptured())
        return false;

    return !g_layoutManager->dragController()->target();
}

PHLLS CFullscreenEdgeReveal::candidateAt(const PHLMONITOR& monitor, const Vector2D& pos, eRevealEdge& edge) const {
    static auto PNAMESPACES = CConfigValue<Config::STRING>("layers:fullscreen_edge_reveal_namespaces");

    edge = REVEAL_EDGE_NONE;

    const auto MONBOX = monitor->logicalBox();
    eRevealEdge atEdge = REVEAL_EDGE_NONE;
    if (pos.y >= MONBOX.y + MONBOX.h - EDGE_PX)
        atEdge = REVEAL_EDGE_BOTTOM;
    else if (pos.y < MONBOX.y + EDGE_PX)
        atEdge = REVEAL_EDGE_TOP;

    if (atEdge == REVEAL_EDGE_NONE)
        return nullptr;

    const std::string NAMESPACES = *PNAMESPACES;

    for (auto const& lsref : monitor->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_TOP]) {
        const auto LS = lsref.lock();
        if (!LS || !LS->mapped() || (LS->m_flags & Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN))
            continue;

        if (!namespaceListed(NAMESPACES, LS->m_namespace))
            continue;

        const CBox BOX = {LS->m_geometry.x + monitor->m_position.x, LS->m_geometry.y + monitor->m_position.y, LS->m_geometry.width, LS->m_geometry.height};
        if (pos.x < BOX.x || pos.x >= BOX.x + BOX.width)
            continue;

        const bool TOUCHES = atEdge == REVEAL_EDGE_BOTTOM ? BOX.y + BOX.height >= MONBOX.y + MONBOX.h - 1 : BOX.y <= MONBOX.y + 1;
        if (!TOUCHES)
            continue;

        edge = atEdge;
        return LS;
    }

    return nullptr;
}

bool CFullscreenEdgeReveal::pointerKeepsReveal(const Vector2D& pos) const {
    const auto LS      = m_revealed.lock();
    const auto MONITOR = m_revealedMonitor.lock();
    if (!LS || !MONITOR)
        return false;

    // dragging out of the Dock or Menu Bar
    if (g_pInputManager->hasHeldButtons())
        return true;

    const auto CLIENT    = clientOf(LS);
    const auto SAMECLIENT = [CLIENT](const PHLLS& other) { return other && CLIENT && clientOf(other) == CLIENT; };

    Vector2D   surfaceCoords;
    PHLLS      found;

    // menus: popups and overlay layers of the same shell client
    if (Desktop::viewState()->hitTest().layerPopupSurfaceAt(pos, MONITOR, &surfaceCoords, &found) && SAMECLIENT(found))
        return true;

    found = nullptr;
    if (Desktop::viewState()->hitTest().layerSurfaceAt(pos, &MONITOR->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY], &surfaceCoords, &found) && SAMECLIENT(found))
        return true;

    std::vector<PHLLSREF> revealedOnly = {LS};
    found                              = nullptr;
    if (Desktop::viewState()->hitTest().layerSurfaceAt(pos, &revealedOnly, &surfaceCoords, &found))
        return true;

    // an open menu that took keyboard focus keeps the bar up even with the pointer elsewhere
    for (const auto LAYER : {ZWLR_LAYER_SHELL_V1_LAYER_TOP, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY}) {
        for (auto const& otherref : MONITOR->m_layerSurfaceLayers[LAYER]) {
            const auto OTHER = otherref.lock();
            if (!OTHER || OTHER == LS || !OTHER->mapped() || !OTHER->m_layerSurface || !SAMECLIENT(OTHER))
                continue;

            if (OTHER->m_layerSurface->m_current.keyboardInteractivity != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE)
                return true;
        }
    }

    return false;
}

void CFullscreenEdgeReveal::evaluate(const Vector2D& delta) {
    static auto PDELAY = CConfigValue<Config::INTEGER>("layers:fullscreen_edge_reveal_delay");

    const auto  NOW = nowMs();
    const auto  POS = g_pInputManager->getMouseCoordsInternal();

    if (const auto LS = m_revealed.lock(); LS) {
        const auto MONITOR = m_revealedMonitor.lock();

        if (!LS->mapped() || !(LS->m_flags & Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN) || LS->m_monitor != MONITOR) {
            // gone, or fullscreen state changed under us and reset the layer flags: nothing left to undo
            m_revealed.reset();
            m_gesture.reset();
            return;
        }

        if (!fullscreenActive(MONITOR) || g_pInputManager->isConstrained() || g_pInputManager->isLocked() || modeFor(m_revealedEdge) == EDGE_REVEAL_OFF) {
            conceal();
            return;
        }

        if (pointerKeepsReveal(POS))
            m_lastKeepMs = NOW;
        else if (NOW - m_lastKeepMs >= CONCEAL_GRACE_MS) {
            conceal();
            return;
        }

        armTimer(POLL_MS);
        return;
    }

    const auto MONITOR = State::monitorState()->query().vec(POS).run();
    if (!MONITOR || !fullscreenActive(MONITOR) || !gestureAllowed()) {
        m_gesture.reset();
        return;
    }

    eRevealEdge edge      = REVEAL_EDGE_NONE;
    auto        candidate = candidateAt(MONITOR, POS, edge);
    const auto  MODE      = modeFor(edge);
    if (MODE == EDGE_REVEAL_OFF) {
        edge      = REVEAL_EDGE_NONE;
        candidate = nullptr;
    } else
        m_gesture.configure(MODE, *PDELAY);

    const bool  PUSHING = (edge == REVEAL_EDGE_BOTTOM && delta.y > 0) || (edge == REVEAL_EDGE_TOP && delta.y < 0);
    const auto  FIRED   = m_gesture.onSample({.edge = edge, .pushing = PUSHING, .buttonsHeld = g_pInputManager->hasHeldButtons(), .timeMs = NOW});

    if (FIRED != REVEAL_EDGE_NONE && candidate) {
        m_revealedMonitor = MONITOR;
        m_revealedEdge    = FIRED;
        reveal(candidate);
        return;
    }

    if (const auto DEADLINE = m_gesture.dwellDeadline(); DEADLINE)
        armTimer(*DEADLINE - NOW);
}

void CFullscreenEdgeReveal::reveal(const PHLLS& layer) {
    LOG(Log::DEBUG, "fullscreen edge reveal: raising layer {} above fullscreen", layer->m_namespace);

    layer->m_flags |= Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN;
    *layer->alpha()[Desktop::View::LS_ALPHA_FADE] = 1.F;

    m_revealed   = layer;
    m_lastKeepMs = nowMs();

    if (const auto MONITOR = m_revealedMonitor.lock(); MONITOR)
        g_pHyprRenderer->damageMonitor(MONITOR);

    armTimer(POLL_MS);

    // let the layer see the pointer that is already resting on it (pointer focus only, never keyboard)
    g_pInputManager->simulateMouseMovement();
}

void CFullscreenEdgeReveal::conceal() {
    const auto LS      = m_revealed.lock();
    const auto MONITOR = m_revealedMonitor.lock();

    m_revealed.reset();
    m_gesture.reset();

    if (!LS)
        return;

    LOG(Log::DEBUG, "fullscreen edge reveal: hiding layer {} below fullscreen again", LS->m_namespace);

    LS->m_flags &= ~Desktop::View::LAYER_FLAG_ABOVE_FULLSCREEN;
    if (MONITOR && LS->isHiddenByFullscreen(MONITOR))
        *LS->alpha()[Desktop::View::LS_ALPHA_FADE] = 0.F;

    if (MONITOR)
        g_pHyprRenderer->damageMonitor(MONITOR);

    g_pInputManager->simulateMouseMovement();
}
