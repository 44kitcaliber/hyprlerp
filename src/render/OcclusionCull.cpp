#include "OcclusionCull.hpp"

#include "../desktop/state/WindowState.hpp"
#include "../desktop/view/window/Window.hpp"
#include "../desktop/view/window/WindowEffectsController.hpp"
#include "../desktop/view/window/WindowPresentation.hpp"
#include "../managers/fullscreen/FullscreenController.hpp"
#include "../managers/overview/MissionControl.hpp"
#include "../output/Monitor.hpp"
#include "../workspace/HLWorkspace.hpp"

#include <cmath>

using namespace Desktop::View;

namespace {
    bool isWorkspaceFullscreenWindow(const PHLWINDOW& w) {
        return Fullscreen::controller()->isFullscreen(w) && !(w->isFloating() && Fullscreen::controller()->isFullscreen(w, Fullscreen::FSMODE_MAXIMIZED));
    }
}

void Render::cullOccludedWindowDamage(const PHLWINDOW& owner, const PHLMONITOR& m, CRegion& pixelDamage) {
    if (pixelDamage.empty() || !owner || !m || !owner->mapped() || (owner->m_state & WINDOW_STATE_PINNED))
        return;
    if (m->needsACopyFB() || m->needsUnmodifiedCopy() || m->m_activeSpecialWorkspace)
        return;
    if (g_pMissionControl && g_pMissionControl->shouldRender(m))
        return;

    const auto ws = owner->presentation().workspace();
    if (!ws || ws != m->m_activeWorkspace || ws->m_renderOffset->isBeingAnimated())
        return;

    const bool  ownerFloating = owner->isFloating();
    const bool  ownerWsFs     = isWorkspaceFullscreenWindow(owner);
    const auto& windows       = Desktop::windowState()->windows();

    bool        seenOwner = false;
    for (const auto& above : windows) {
        if (above == owner) {
            seenOwner = true;
            continue;
        }
        if (!above || !above->mapped() || above->isHidden())
            continue;
        if (above->presentation().workspace() != ws)
            continue;

        const bool aboveWsFs = isWorkspaceFullscreenWindow(above);
        const bool isAbove =
            (aboveWsFs && !ownerWsFs && !(ownerFloating && owner->shouldRenderOverFullscreen())) || (!aboveWsFs && above->isFloating() && (!ownerFloating || seenOwner));
        if (!isAbove)
            continue;

        if (above->positionAnimation()->isBeingAnimated() || above->sizeAnimation()->isBeingAnimated() || above->sizeChangeAnimationActive() ||
            above->effects().hasActiveTransformers())
            continue;

        auto& pres = above->presentation();
        if (pres.alphaValue(WINDOW_ALPHA_FADE) < 1.F || pres.alphaValue(WINDOW_ALPHA_FULLSCREEN) < 1.F || pres.alphaValue(WINDOW_ALPHA_ACTIVE) < 1.F)
            continue;
        if (!pres.opaque() && !above->m_ruleApplicator->RGBX().valueOrDefault())
            continue;

        CBox aboveBox = above->getWindowMainSurfaceBox();
        aboveBox.translate(-m->m_position).scale(m->m_scale).round();
        if (aboveBox.empty())
            continue;

        CRegion    opaqueAbove{aboveBox};
        const auto r = (pres.surfaceRounding() * m->m_scale).clamped(aboveBox.size());
        if (r.isRounded()) {
            const double x0  = aboveBox.x;
            const double y0  = aboveBox.y;
            const double x1  = aboveBox.x + aboveBox.w;
            const double y1  = aboveBox.y + aboveBox.h;
            const auto   cut = [&](float rad, double cx, double cy) {
                if (rad <= 0.F)
                    return;
                const double pad = std::ceil(sc<double>(rad) + 1.0);
                opaqueAbove.subtract(CBox{cx, cy, pad, pad});
            };
            cut(r.topLeft, x0, y0);
            cut(r.topRight, x1 - std::ceil(sc<double>(r.topRight) + 1.0), y0);
            cut(r.bottomRight, x1 - std::ceil(sc<double>(r.bottomRight) + 1.0), y1 - std::ceil(sc<double>(r.bottomRight) + 1.0));
            cut(r.bottomLeft, x0, y1 - std::ceil(sc<double>(r.bottomLeft) + 1.0));
        }

        pixelDamage.subtract(opaqueAbove);
        if (pixelDamage.empty())
            return;
    }
}
