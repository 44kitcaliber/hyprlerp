#include "SurfacePassElement.hpp"
#include "../OpenGL.hpp"
#include "../../desktop/view/WLSurface.hpp"
#include "../../desktop/view/LayerSurface.hpp"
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
    if (!m_data.popup && m_data.surfaceCounter > 0 && !m_data.subsurfaceBlur)
        return false;

    auto        PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);

    const float ALPHA = m_data.alpha * m_data.fadeAlpha * (PSURFACE ? PSURFACE->m_alphaModifier * PSURFACE->m_overallOpacity : 1.F);
    const bool  BLUR  = m_data.blur && (!m_data.texture || !m_data.texture->m_opaque || ALPHA < 1.F);

    if (!m_data.pLS && !m_data.pWindow)
        return BLUR;

    if (m_data.popup)
        return BLUR;

    if (m_data.useBlurShapes && m_data.blurShapes.empty())
        return false;

    const bool NEWOPTIM   = g_pHyprRenderer->shouldUseNewBlurOptimizations(ctx, m_data.pLS, m_data.pWindow);
    const bool FORCE_LIVE = m_data.blockBlurOptimization || m_data.liquid || m_data.useBlurShapes || m_data.blurMask > 0.F || m_data.blurVariant.has_value() || m_data.blurStrength < 0.999F;

    return BLUR && (FORCE_LIVE || !NEWOPTIM);
}

bool CSurfacePassElement::needsPrecomputeBlur(Render::CRenderContext& ctx) {
    if (!m_data.popup && m_data.surfaceCounter > 0 && !m_data.subsurfaceBlur)
        return false;

    if (m_data.useBlurShapes && m_data.blurShapes.empty())
        return false;

    auto        PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);

    const float ALPHA = m_data.alpha * m_data.fadeAlpha * (PSURFACE ? PSURFACE->m_alphaModifier * PSURFACE->m_overallOpacity : 1.F);
    const bool  BLUR  = m_data.blur && (!m_data.texture || !m_data.texture->m_opaque || ALPHA < 1.F);

    if (!m_data.pLS && !m_data.pWindow)
        return BLUR;

    if (m_data.popup)
        return false;

    const bool NEWOPTIM   = g_pHyprRenderer->shouldUseNewBlurOptimizations(ctx, m_data.pLS, m_data.pWindow);
    const bool FORCE_LIVE = m_data.blockBlurOptimization || m_data.liquid || m_data.useBlurShapes || m_data.blurMask > 0.F || m_data.blurVariant.has_value() || m_data.blurStrength < 0.999F;

    return BLUR && NEWOPTIM && !FORCE_LIVE;
}

std::optional<CBox> CSurfacePassElement::boundingBox(Render::CRenderContext& ctx) {
    return getTexBox();
}

CRegion CSurfacePassElement::liveBlurRegion(Render::CRenderContext& ctx) {
    const CBox TEX_BOX = getTexBox();
    if (TEX_BOX.width < 1.0 || TEX_BOX.height < 1.0)
        return {};

    if (m_data.useBlurShapes) {
        if (m_data.blurShapes.empty() || !m_data.surface || m_data.surface->m_current.size.x <= 0 || m_data.surface->m_current.size.y <= 0)
            return {};
        const Vector2D scale = TEX_BOX.size() / m_data.surface->m_current.size;
        CRegion        roi;
        for (const auto& sh : m_data.blurShapes) {
            CBox b = {
                TEX_BOX.x + sh.box.x * scale.x,
                TEX_BOX.y + sh.box.y * scale.y,
                sh.box.width * scale.x,
                sh.box.height * scale.y,
            };
            b.expand(2.0);
            b = b.intersection(TEX_BOX);
            if (b.width >= 1.0 && b.height >= 1.0)
                roi.add(b);
        }
        return roi;
    }

    // Clip blur_input_region layers to their padded input region so hidden/click-through areas don't break occlusion.
    if (m_data.pLS && m_data.pLS->m_ruleApplicator->blurInputRegion().valueOrDefault() && m_data.surface && !m_data.surface->m_current.inputIsInfinite &&
        m_data.surface->m_current.size.x > 0 && m_data.surface->m_current.size.y > 0) {
        if (!m_data.surface->m_current.input.empty()) {
            CRegion roi = m_data.surface->m_current.input;
            roi.expand(72.0);
            roi.intersect(0, 0, m_data.surface->m_current.size.x, m_data.surface->m_current.size.y);
            roi.scale(TEX_BOX.size() / m_data.surface->m_current.size);
            roi.translate(TEX_BOX.pos());
            roi.intersect(TEX_BOX);
            return roi;
        }
        if (m_data.liquidMaskCache && m_data.liquidMaskCache->valid && m_data.pMonitor && m_data.pMonitor->m_scale > 0.F) {
            CBox cached = m_data.liquidMaskCache->renderBox.copy().scale(1.0 / m_data.pMonitor->m_scale).intersection(TEX_BOX);
            return (cached.width >= 1.0 && cached.height >= 1.0) ? CRegion{cached} : CRegion{};
        }
        return {};
    }

    auto        PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);
    const float ALPHA    = m_data.alpha * m_data.fadeAlpha * (PSURFACE ? PSURFACE->m_alphaModifier * PSURFACE->m_overallOpacity : 1.F);
    if (m_data.blurMask <= 0.F && ALPHA >= 1.F && m_data.surface && m_data.surface->m_current.size.x > 0 && m_data.surface->m_current.size.y > 0) {
        CBox srcBox = {{}, m_data.surface->m_current.size};
        if (m_data.mainSurface && m_data.pWindow) {
            if (const auto CROP = m_data.pWindow->clientGeometryCrop(); CROP && CROP->width > 0 && CROP->height > 0)
                srcBox = *CROP;
        }
        pixman_box32_t pb  = {sc<int>(std::floor(srcBox.x)), sc<int>(std::floor(srcBox.y)), sc<int>(std::ceil(srcBox.x + srcBox.width)),
                              sc<int>(std::ceil(srcBox.y + srcBox.height))};
        CRegion        inv = m_data.surface->m_current.opaque;
        inv.invert(&pb).intersect(srcBox);
        if (inv.empty())
            return {};
        if (srcBox.x != 0 || srcBox.y != 0)
            inv.translate(-srcBox.pos());
        inv.scale(TEX_BOX.size() / srcBox.size());
        inv.translate(TEX_BOX.pos());
        inv.intersect(TEX_BOX);
        return inv;
    }

    return CRegion{TEX_BOX};
}

CRegion CSurfacePassElement::opaqueRegion(Render::CRenderContext& ctx) {
    auto        PSURFACE = Desktop::View::CWLSurface::fromResource(m_data.surface);

    const float ALPHA = m_data.alpha * m_data.fadeAlpha * (PSURFACE ? PSURFACE->m_alphaModifier * PSURFACE->m_overallOpacity : 1.F);

    if (ALPHA < 1.F)
        return {};

    const float  SCALE         = m_data.pMonitor && m_data.pMonitor->m_scale > 0.F ? m_data.pMonitor->m_scale : 1.F;
    const double LOGICAL_ROUND = (!m_data.dontRound && m_data.rounding > 0) ? std::ceil(m_data.rounding / SCALE) : 0.0;
    const auto   TEX_BOX       = getTexBox();

    if (m_data.surface && m_data.mainSurface && m_data.pWindow) {
        if (const auto CROP = m_data.pWindow->clientGeometryCrop(); CROP.has_value() && CROP->width > 0 && CROP->height > 0) {
            CRegion opaqueSurf = m_data.surface->m_current.opaque.copy().intersect(*CROP).translate(-CROP->pos());
            opaqueSurf.scale(TEX_BOX.size() / CROP->size());
            return opaqueSurf.translate(TEX_BOX.pos()).expand(-LOGICAL_ROUND);
        }
    }

    if (m_data.surface && m_data.surface->m_current.size.x > 0 && m_data.surface->m_current.size.y > 0) {
        CRegion opaqueSurf = m_data.surface->m_current.opaque.copy().intersect(CBox{{}, m_data.surface->m_current.size});
        opaqueSurf.scale(TEX_BOX.size() / m_data.surface->m_current.size);
        return opaqueSurf.translate(TEX_BOX.pos()).expand(-LOGICAL_ROUND);
    }

    return m_data.texture && m_data.texture->m_opaque ? CRegion{TEX_BOX}.expand(-LOGICAL_ROUND) : CRegion{};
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
