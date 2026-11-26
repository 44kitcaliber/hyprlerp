#include "SurfacePassElement.hpp"
#include "../OpenGL.hpp"
#include "../../desktop/view/WLSurface.hpp"
#include "../../desktop/view/window/Window.hpp"
#include "../../protocols/core/Compositor.hpp"
#include "../../protocols/DRMSyncobj.hpp"
#include "../../managers/input/InputManager.hpp"
#include "../../layout/LayoutManager.hpp"
#include "../Renderer.hpp"

#include <hyprutils/math/Box.hpp>
#include <hyprutils/math/Vector2D.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>
using namespace Hyprutils::Utils;

static bool isInteractiveResize(const PHLWINDOW& window) {
    if (!window || !g_layoutManager || !g_layoutManager->dragController())
        return false;

    const auto TARGET = g_layoutManager->dragController()->target();
    return TARGET && TARGET->window() == window && g_layoutManager->dragController()->mode() == MBIND_RESIZE;
}

static std::optional<CBox> activeStretchCrop(const CSurfacePassElement::SRenderData& data) {
    if (data.popup || !data.pWindow || !data.pWindow->sizeAnimation() || !data.pWindow->sizeAnimation()->isBeingAnimated())
        return std::nullopt;

    if (isInteractiveResize(data.pWindow))
        return std::nullopt;

    const auto CROP = data.pWindow->clientGeometryCrop();
    if (!CROP.has_value() || CROP->w < 1 || CROP->h < 1 || data.w < 1 || data.h < 1)
        return std::nullopt;

    if (CROP->w == data.w && CROP->h == data.h)
        return std::nullopt;

    return CROP;
}

static Vector2D stretchedSubsurfaceOrigin(const CSurfacePassElement::SRenderData& data, const CBox& crop) {
    const Vector2D K           = {data.w / crop.w, data.h / crop.h};
    const Vector2D CROP_ORIGIN = crop.pos() - data.pWindow->backend().geometry().box.pos();
    return CROP_ORIGIN + ((data.localPos - CROP_ORIGIN) * K);
}

CSurfacePassElement::CSurfacePassElement(const CSurfacePassElement::SRenderData& data_) : m_data(data_) {
    ;
}

CBox CSurfacePassElement::getTexBox() {
    if (m_texBoxCached)
        return m_cachedTexBox;

    const double outputX = -m_data.pMonitor->m_position.x, outputY = -m_data.pMonitor->m_position.y;

    const bool   INTERACTIVERESIZEINPROGRESS = isInteractiveResize(m_data.pWindow);
    auto         PSURFACE                    = Desktop::View::CWLSurface::fromResource(m_data.surface);
    const auto   CROP                        = m_data.pWindow ? m_data.pWindow->clientGeometryCrop() : std::nullopt;
    const auto   STRETCH_CROP                = activeStretchCrop(m_data);

    CBox         windowBox;
    if (m_data.surface && m_data.mainSurface) {
        windowBox = {sc<int>(outputX) + m_data.pos.x + m_data.localPos.x, sc<int>(outputY) + m_data.pos.y + m_data.localPos.y, m_data.w, m_data.h};

        // however, if surface buffer w / h < box, we need to adjust them
        const auto PWINDOW = PSURFACE ? Desktop::View::CWindow::fromView(PSURFACE->view()) : nullptr;

        if (CROP.has_value()) {
            if (!STRETCH_CROP.has_value()) {
                windowBox.width  = std::min(CROP->w, m_data.w);
                windowBox.height = std::min(CROP->h, m_data.h);
            }
        } else if (PSURFACE && !PSURFACE->m_fillIgnoreSmall && PSURFACE->small() /* guarantees PWINDOW */) {
            const auto CORRECT  = PSURFACE->correctSmallVec();
            const auto SIZE     = PSURFACE->resource()->m_current.size;
            const auto REPORTED = PWINDOW->backend().reportedSize();

            if (!INTERACTIVERESIZEINPROGRESS) {
                windowBox.translate(CORRECT);

                const auto REALSIZE = PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                windowBox.width     = SIZE.x * (REALSIZE.x / REPORTED.x);
                windowBox.height    = SIZE.y * (REALSIZE.y / REPORTED.y);
            } else {
                windowBox.width  = SIZE.x;
                windowBox.height = SIZE.y;
            }
        }
    } else { //  here we clamp to 2, these might be some tiny specks

        const auto SURFSIZE = m_data.surface->m_current.size;

        if (STRETCH_CROP.has_value()) {
            const Vector2D K             = {m_data.w / STRETCH_CROP->w, m_data.h / STRETCH_CROP->h};
            const Vector2D SCALED_ORIGIN = stretchedSubsurfaceOrigin(m_data, *STRETCH_CROP);
            windowBox = {sc<int>(outputX) + m_data.pos.x + SCALED_ORIGIN.x, sc<int>(outputY) + m_data.pos.y + SCALED_ORIGIN.y, std::max(sc<double>(SURFSIZE.x) * K.x, 2.0),
                         std::max(sc<double>(SURFSIZE.y) * K.y, 2.0)};
        } else {
            windowBox = {sc<int>(outputX) + m_data.pos.x + m_data.localPos.x, sc<int>(outputY) + m_data.pos.y + m_data.localPos.y, std::max(sc<float>(SURFSIZE.x), 2.F),
                         std::max(sc<float>(SURFSIZE.y), 2.F)};
            if (m_data.pWindow && m_data.pWindow->sizeAnimation() && m_data.pWindow->sizeAnimation()->isBeingAnimated() && m_data.surface && !m_data.mainSurface &&
                m_data.squishOversized /* subsurface */) {
                // adjust subsurfaces to the window
                const auto REPORTED = m_data.pWindow->backend().reportedSize();
                if (REPORTED.x != 0 && REPORTED.y != 0) {
                    const auto REALSIZE = m_data.pWindow->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                    windowBox.width     = (windowBox.width / REPORTED.x) * REALSIZE.x;
                    windowBox.height    = (windowBox.height / REPORTED.y) * REALSIZE.y;
                }
            }
        }
    }

    if (m_data.squishOversized) {
        if (m_data.localPos.x + windowBox.width > m_data.w)
            windowBox.width = m_data.w - m_data.localPos.x;
        if (m_data.localPos.y + windowBox.height > m_data.h)
            windowBox.height = m_data.h - m_data.localPos.y;
    }

    m_cachedTexBox = windowBox;
    m_texBoxCached = true;

    return m_cachedTexBox;
}

bool CSurfacePassElement::needsLiveBlur(Render::CRenderContext& ctx) {
    auto        PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);

    const float ALPHA = m_data.alpha * m_data.fadeAlpha * (PSURFACE ? PSURFACE->m_alphaModifier * PSURFACE->m_overallOpacity : 1.F);
    const bool  BLUR  = m_data.blur && (!m_data.texture || !m_data.texture->m_opaque || ALPHA < 1.F);

    if (!m_data.pLS && !m_data.pWindow)
        return BLUR;

    if (m_data.popup)
        return BLUR;

    const bool NEWOPTIM = g_pHyprRenderer->shouldUseNewBlurOptimizations(ctx, m_data.pLS, m_data.pWindow);

    return BLUR && (m_data.blockBlurOptimization || !NEWOPTIM);
}

bool CSurfacePassElement::needsPrecomputeBlur(Render::CRenderContext& ctx) {
    auto        PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);

    const float ALPHA = m_data.alpha * m_data.fadeAlpha * (PSURFACE ? PSURFACE->m_alphaModifier * PSURFACE->m_overallOpacity : 1.F);
    const bool  BLUR  = m_data.blur && (!m_data.texture || !m_data.texture->m_opaque || ALPHA < 1.F);

    if (!m_data.pLS && !m_data.pWindow)
        return BLUR;

    if (m_data.popup)
        return false;

    const bool NEWOPTIM = g_pHyprRenderer->shouldUseNewBlurOptimizations(ctx, m_data.pLS, m_data.pWindow);

    return BLUR && NEWOPTIM && !m_data.blockBlurOptimization;
}

std::optional<CBox> CSurfacePassElement::boundingBox(Render::CRenderContext& ctx) {
    return getTexBox();
}

CRegion CSurfacePassElement::opaqueRegion(Render::CRenderContext& ctx) {
    auto        PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);

    const float ALPHA = m_data.alpha * m_data.fadeAlpha * (PSURFACE ? PSURFACE->m_alphaModifier * PSURFACE->m_overallOpacity : 1.F);

    if (ALPHA < 1.F)
        return {};

    if (m_data.surface && m_data.mainSurface && m_data.pWindow) {
        if (const auto CROP = m_data.pWindow->clientGeometryCrop(); CROP.has_value()) {
            CRegion    opaqueSurf = m_data.surface->m_current.opaque.copy().intersect(*CROP).translate(-CROP->pos());
            const auto TEX_BOX    = getTexBox();
            opaqueSurf.scale(TEX_BOX.size() / CROP->size());
            return opaqueSurf.translate(m_data.pos + m_data.localPos - m_data.pMonitor->m_position).expand(-m_data.rounding);
        }
    }

    if (m_data.surface && m_data.surface->m_current.size == Vector2D{m_data.w, m_data.h}) {
        CRegion    opaqueSurf = m_data.surface->m_current.opaque.copy().intersect(CBox{{}, {m_data.w, m_data.h}});
        const auto texBox     = getTexBox();
        opaqueSurf.scale(texBox.size() / Vector2D{m_data.w, m_data.h});
        return opaqueSurf.translate(m_data.pos + m_data.localPos - m_data.pMonitor->m_position).expand(-m_data.rounding);
    }

    return m_data.texture && m_data.texture->m_opaque ? boundingBox(ctx)->expand(-m_data.rounding) : CRegion{};
}

CRegion CSurfacePassElement::visibleRegion(Render::CRenderContext& ctx, bool& cancel) {
    auto PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);
    if (!PSURFACE)
        return {};

    const auto& bufferSize = m_data.surface->m_current.bufferSize;

    auto        visibleRegion = PSURFACE->m_visibleRegion.copy();
    if (visibleRegion.empty())
        return {};

    visibleRegion.intersect(CBox(Vector2D(), bufferSize));

    if (visibleRegion.empty()) {
        cancel = true;
        return visibleRegion;
    }

    // deal with any rounding errors that might come from scaling
    visibleRegion.expand(1);

    auto uvTL = ctx.m_data.primarySurfaceUVTopLeft;
    auto uvBR = ctx.m_data.primarySurfaceUVBottomRight;

    if (uvTL == Vector2D(-1, -1))
        uvTL = Vector2D(0, 0);

    if (uvBR == Vector2D(-1, -1))
        uvBR = Vector2D(1, 1);

    visibleRegion.translate(-uvTL * bufferSize);

    auto texBox = getTexBox();
    texBox.scale(m_data.pMonitor->m_scale);
    texBox.round();

    visibleRegion.scale((Vector2D(1, 1) / (uvBR - uvTL)) * (texBox.size() / bufferSize));

    Vector2D surfaceOrigin = m_data.localPos;
    if (!m_data.mainSurface) {
        if (const auto STRETCH_CROP = activeStretchCrop(m_data); STRETCH_CROP.has_value())
            surfaceOrigin = stretchedSubsurfaceOrigin(m_data, *STRETCH_CROP);
    }
    visibleRegion.translate((m_data.pos + surfaceOrigin - m_data.pMonitor->m_position) * m_data.pMonitor->m_scale);

    return visibleRegion;
}

void CSurfacePassElement::discard(Render::CRenderContext& ctx) {
    if (!ctx.m_blockSurfaceFeedback) {
        LOG(Log::TRACE, "discard for invisible surface");
        m_data.surface->presentFeedback(m_data.when, m_data.pMonitor->m_self.lock(), true);
    }
}
