#include "WindowMotion.hpp"
#include "DockTargets.hpp"
#include "Genie.hpp"
#include "WindowMath.hpp"

#include "../../../animation/AnimationManager.hpp"
#include "../../../config/shared/animation/AnimationTree.hpp"
#include "../../../debug/log/Logger.hpp"
#include "../../../desktop/state/FocusState.hpp"
#include "../../../desktop/view/window/Window.hpp"
#include "../../../desktop/view/window/WindowPresentation.hpp"
#include "../../../event/EventBus.hpp"
#include "../../../output/Monitor.hpp"
#include "../../../protocols/core/Compositor.hpp"
#include "../../Renderer.hpp"

#include <algorithm>
#include <unordered_map>
#include <vector>

using namespace TitleBarDecor;

namespace {
    std::vector<CHyprSignalListener>             g_listeners;
    std::unordered_map<PHLWINDOWREF, UP<CGenie>> g_effects;
    std::vector<UP<CGenie>>                      g_closing;

    // Cache the last 2 minimized snapshots so restore skips makeSnapshotFB() when unchanged.
    struct SMinimizedSnapshotEntry {
        PHLWINDOWREF             window;
        PHLMONITORREF            monitor;
        CBox                     windowBox;
        uint64_t                 commitSerial = 0;
        SP<Render::IFramebuffer> snapshot;
    };
    std::vector<SMinimizedSnapshotEntry> g_minimizedCache;

    uint64_t                             surfaceCommitSerial(const PHLWINDOW& window) {
        if (!window || !window->wlSurface() || !window->wlSurface()->resource())
            return 0;
        return window->wlSurface()->resource()->commitSerial();
    }

    void dropMinimizedSnapshot(const PHLWINDOW& window) {
        std::erase_if(g_minimizedCache, [&](const auto& e) { return e.window.expired() || e.window.lock() == window; });
    }

    void cacheMinimizedSnapshot(const PHLWINDOW& window, const SP<Render::IFramebuffer>& snapshot) {
        if (!window || !snapshot || !snapshot->isAllocated())
            return;
        dropMinimizedSnapshot(window);
        while (g_minimizedCache.size() >= 2)
            g_minimizedCache.erase(g_minimizedCache.begin());
        g_minimizedCache.push_back(SMinimizedSnapshotEntry{
            .window       = window,
            .monitor      = window->m_monitor,
            .windowBox    = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT),
            .commitSerial = surfaceCommitSerial(window),
            .snapshot     = snapshot,
        });
    }

    SP<Render::IFramebuffer> takeCachedRestoreSnapshot(const PHLWINDOW& window) {
        if (!window)
            return nullptr;
        SP<Render::IFramebuffer> hit;
        const auto               curBox    = window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        const uint64_t           curSerial = surfaceCommitSerial(window);
        for (auto it = g_minimizedCache.begin(); it != g_minimizedCache.end();) {
            if (it->window.expired()) {
                it = g_minimizedCache.erase(it);
                continue;
            }
            if (it->window.lock() == window) {
                if (it->monitor == window->m_monitor && it->windowBox == curBox && it->commitSerial == curSerial && it->snapshot && it->snapshot->isAllocated())
                    hit = it->snapshot;
                it = g_minimizedCache.erase(it);
                break;
            }
            ++it;
        }
        return hit;
    }

    struct SOpening {
        PHLWINDOWREF    window;
        PHLMONITORREF   monitor;
        PHLWORKSPACEREF workspace;
        CBox            target;
    };

    std::unordered_map<PHLWINDOWREF, SOpening> g_opening;

    void                                       resetWorkspaceFade(PHLWINDOW window) {
        window->presentation().alpha(Desktop::View::WINDOW_ALPHA_MOVE_TO_WORKSPACE)->setValueAndWarp(1.F);
        window->presentation().alpha(Desktop::View::WINDOW_ALPHA_MOVE_FROM_WORKSPACE)->setValueAndWarp(1.F);
        window->presentation().resetMonitorMovedFrom();
    }

    CBox localTarget(PHLWINDOW window) {
        const auto MONITOR = window->m_monitor.lock();
        const auto T       = window->minimizeTargetBox();
        if (!MONITOR)
            return {};
        const auto L = WindowMath::toMonitorLocal({T.x, T.y, T.w, T.h}, {MONITOR->m_position.x, MONITOR->m_position.y});
        return {L.x, L.y, L.w, L.h};
    }

    void nativeMinimize(PHLWINDOW window, bool minimizing) {
        if (!window)
            return;
        const char* kind = minimizing ? "minimize" : "restore";
        if (!Style::motionEnabled()) {
            LOG(Log::DEBUG, "[titlebar] genie fallback ({}): window motion is off", kind);
            return;
        }
        if (minimizing)
            g_opening.erase(window);
        if (const auto EXISTING = g_effects.find(window); EXISTING != g_effects.end()) {
            window->takeOverMinimizeVisual();
            EXISTING->second->toward(minimizing);
            return;
        }
        SP<Render::IFramebuffer> snapshot;
        if (minimizing) {
            snapshot = window->minimizeSnapshot();
            if (!snapshot) {
                LOG(Log::DEBUG, "[titlebar] genie fallback (minimize): the core offered no snapshot");
                return;
            }
            if (!window->shouldBlur())
                cacheMinimizedSnapshot(window, snapshot);
        } else {
            window->finishAnimation();
            resetWorkspaceFade(window);
            snapshot = takeCachedRestoreSnapshot(window);
        }
        if (auto effect = CGenie::capture(window, localTarget(window), minimizing ? 0.F : 1.F, snapshot)) {
            window->takeOverMinimizeVisual();
            effect->toward(minimizing);
            g_effects.insert_or_assign(window, std::move(effect));
            LOG(Log::DEBUG, "[titlebar] genie played ({})", kind);
        } else
            LOG(Log::DEBUG, "[titlebar] genie fallback ({}): capture failed", kind);
    }

    void finishShadow(PHLWINDOW window) {
        const auto CONFIG = Config::animationTree()->getAnimationPropertyConfig("fadeShadow");
        const auto ACTIVE = Animation::mgr()->m_vActiveAnimatedVariables;
        for (const auto& weak : ACTIVE) {
            const auto VAR = weak.get();
            if (!VAR || VAR->m_Type != AVARTYPE_FLOAT || VAR->getConfig().lock() != CONFIG)
                continue;
            if (sc<CAnimatedVariable<float>*>(VAR)->m_Context.pWindow == window)
                VAR->warp();
        }
    }

    void launch(PHLWINDOW window, const CBox& target) {
        window->finishAnimation();
        const auto& FADE = window->presentation().alpha(Desktop::View::WINDOW_ALPHA_FADE);
        const float FROM = FADE->value(), GOAL = FADE->goal();
        const float DIM = window->presentation().dimPercent();
        if (window == Desktop::focusState()->window())
            window->presentation().warpDimPercent(0.F);
        FADE->setValueAndWarp(1.F);
        finishShadow(window);
        if (auto effect = CGenie::capture(window, target, 1.F)) {
            effect->toward(false);
            g_effects.insert_or_assign(window, std::move(effect));
        } else {
            FADE->setValueAndWarp(FROM);
            *FADE = GOAL;
            window->presentation().warpDimPercent(DIM);
            window->presentation().refreshValues();
        }
    }

    void closed(PHLWINDOW window) {
        if (!window)
            return;
        g_opening.erase(window);
        dropMinimizedSnapshot(window);
        const auto TARGET = DockTargets::find(window, true);
        UP<CGenie> effect;
        if (const auto IT = g_effects.find(window); IT != g_effects.end()) {
            if (TARGET)
                effect = std::move(IT->second);
            g_effects.erase(IT);
        } else if (TARGET) {
            effect = CGenie::capture(window, *TARGET, 0.F);
        }
        if (effect && Style::motionEnabled() && effect->valid()) {
            window->presentation().alpha(Desktop::View::WINDOW_ALPHA_FADE)->setValueAndWarp(0.F);
            effect->close();
            g_closing.push_back(std::move(effect));
        }
        DockTargets::forget(window);
    }

    bool normalRender(const Render::CRenderContext& ctx) {
        return !ctx.m_renderingSnapshot && !ctx.m_renderingCapture && ctx.m_mode == Render::RENDER_MODE_NORMAL;
    }

    void beforeFrame(PHLMONITOR monitor) {
        const bool ENABLED = Style::motionEnabled();
        std::erase_if(g_opening, [&](const auto& entry) {
            if (entry.first.expired())
                return true;
            const auto& OPEN = entry.second;
            const auto  W    = OPEN.window.lock();
            if (!ENABLED || !validMapped(W) || !W->m_workspace || W->m_monitor != OPEN.monitor || W->m_workspace != OPEN.workspace || !W->m_workspace->visible())
                return true;
            if (OPEN.monitor.lock() != monitor)
                return false;
            launch(W, OPEN.target);
            return true;
        });
        std::erase_if(g_minimizedCache, [](const auto& e) { return e.window.expired(); });
        std::erase_if(g_effects, [ENABLED](const auto& entry) { return entry.first.expired() || !ENABLED || !entry.second->valid() || entry.second->finished(); });
        std::erase_if(g_closing, [ENABLED](const auto& effect) { return !ENABLED || !effect->valid() || effect->finished(); });
        auto resetSolitary = [&](const auto& effect) {
            if (effect->monitor() == monitor)
                monitor->m_solitaryClient.reset();
        };
        for (const auto& [_, effect] : g_effects)
            resetSolitary(effect);
        for (const auto& effect : g_closing)
            resetSolitary(effect);
    }

    void paint(const Event::SRenderStageEvent& event) {
        if (event.stage != RENDER_POST_WINDOWS || !event.context || !normalRender(event.context->get()))
            return;
        for (const auto& [_, effect] : g_effects)
            if (effect->monitor() == event.monitor)
                effect->paint(event.context->get());
        for (const auto& effect : g_closing)
            if (effect->monitor() == event.monitor)
                effect->paint(event.context->get());
    }
}

CWindowMotion::CWindowMotion() {
    auto& events = Event::bus()->m_events;
    g_listeners.emplace_back(events.render.preChecks.listen(beforeFrame));
    g_listeners.emplace_back(events.tick.listen([] {
        const bool ENABLED = Style::motionEnabled();
        std::erase_if(g_effects, [ENABLED](const auto& entry) { return entry.first.expired() || !ENABLED || !entry.second->valid() || entry.second->finished(); });
        std::erase_if(g_closing, [ENABLED](const auto& effect) { return !ENABLED || !effect->valid() || effect->finished(); });
    }));
    g_listeners.emplace_back(events.render.stage.listen(paint));
    g_listeners.emplace_back(events.window.openLate.listen([](PHLWINDOW w) {
        if (!w->positionAnimation()->isBeingAnimated())
            w->positionAnimation()->onAnimationEnd();
        if (!w->sizeAnimation()->isBeingAnimated())
            w->sizeAnimation()->onAnimationEnd();
        if (Style::motionEnabled())
            if (const auto TARGET = DockTargets::find(w))
                g_opening.insert_or_assign(w, SOpening{w, w->m_monitor, w->m_workspace, *TARGET});
    }));
    g_listeners.emplace_back(events.window.close.listen(closed));
    g_listeners.emplace_back(events.window.minimize.listen(nativeMinimize));
    g_listeners.emplace_back(events.monitor.removed.listen([](PHLMONITOR m) {
        DockTargets::forget(m);
        std::erase_if(g_opening, [&](const auto& entry) { return entry.first.expired() || entry.second.monitor.lock() == m; });
        std::erase_if(g_effects, [&](const auto& entry) { return entry.first.expired() || entry.second->monitor() == m; });
        std::erase_if(g_closing, [&](const auto& effect) { return effect->monitor() == m; });
        std::erase_if(g_minimizedCache, [&](const auto& e) { return e.window.expired() || e.monitor.lock() == m; });
    }));
    g_listeners.emplace_back(events.config.reloaded.listen([] {
        g_opening.clear();
        g_effects.clear();
        g_closing.clear();
        g_minimizedCache.clear();
    }));
}

CWindowMotion::~CWindowMotion() {
    g_listeners.clear();
    g_opening.clear();
    g_effects.clear();
    g_closing.clear();
    g_minimizedCache.clear();
    DockTargets::clear();
    CGenie::clearPass();
}

bool CWindowMotion::suppressed(PHLWINDOW window) const {
    return window && g_effects.contains(window) && Style::motionEnabled();
}

bool CWindowMotion::isHiddenByMotion(const Render::CRenderContext& ctx, PHLWINDOW window) const {
    return normalRender(ctx) && suppressed(window);
}
