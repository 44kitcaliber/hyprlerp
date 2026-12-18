#include "Pass.hpp"
#include "../SceneResources.hpp"
#include "../OpenGL.hpp"
#include "../transformer/Transformer.hpp"
#include <algorithm>
#include <ranges>
#include "../../Compositor.hpp"
#include "../../config/ConfigValue.hpp"
#include "../../desktop/view/WLSurface.hpp"
#include "../../seat/SeatManager.hpp"
#include "../../eventLoop/EventLoopManager.hpp"
#include "../../render/Renderer.hpp"
#include "../../desktop/state/FocusState.hpp"
#include "../../desktop/view/window/Window.hpp"
#include "../../desktop/view/window/WindowPresentation.hpp"
#include "../../overview/MissionControl.hpp"
#include "../../screenshare/ScreenshareManager.hpp"
#include "../../protocols/ColorManagement.hpp"
#include "../../protocols/core/Compositor.hpp"
#include "../../state/MonitorState.hpp"
#include "../gl/blur/Liquid.hpp"
#include "RectPassElement.hpp"
#include "SurfacePassElement.hpp"
#include "ClearPassElement.hpp"
#include "TexPassElement.hpp"
#include "BorderPassElement.hpp"
#include "ShadowPassElement.hpp"
#include "InnerGlowPassElement.hpp"
#include "RendererHintsPassElement.hpp"
#include "BackdropScopePassElement.hpp"
#include "../BackdropHash.hpp"
#include "../decorations/CHyprDropShadowDecoration.hpp"
#include "../decorations/CHyprInnerGlowDecoration.hpp"
#include "macros.hpp"
#include <cmath>

using namespace Render;

namespace {
    namespace BH = Render::BackdropHash;

    CRegion elementLiveBlurRegion(IPassElement* el, CRenderContext& ctx) {
        if (el->type() == EK_SURFACE)
            return static_cast<CSurfacePassElement*>(el)->liveBlurRegion(ctx);
        const auto BB = el->boundingBox(ctx);
        return BB ? CRegion{*BB} : CRegion{};
    }

    CRegion elementLiveBlurPixelRegion(IPassElement* el, CRenderContext& ctx, double scale) {
        if (el->type() == EK_SURFACE) {
            const auto REG = static_cast<CSurfacePassElement*>(el)->liveBlurRegion(ctx);
            CRegion    out;
            REG.forEachRect([&](const auto& rect) { out.add(pixelBoxForLogical(CBox(rect.x1, rect.y1, rect.x2 - rect.x1, rect.y2 - rect.y1), scale)); });
            return out;
        }
        const auto BB = el->boundingBox(ctx);
        RASSERT(BB, "No bounding box for an element with live blur is illegal");
        return CRegion{pixelBoxForLogical(*BB, scale)};
    }

    CRegion scaleOpaqueRegion(CRegion opaque, double scale) {
        if (opaque.empty())
            return {};
        // scale and rounding is very particular so we have to use CBoxes scale and round functions
        if (pixman_region32_n_rects(opaque.pixman()) == 1)
            return opaque.getExtents().scale(scale).round();

        CRegion scaledRegion;
        opaque.forEachRect([&scaledRegion, scale](const auto& RECT) { scaledRegion.add(CBox(RECT.x1, RECT.y1, RECT.x2 - RECT.x1, RECT.y2 - RECT.y1).scale(scale).round()); });
        return scaledRegion;
    }

    void elementBlurCacheParams(IPassElement* el, std::optional<eBlurType>& outVariant, float& outStrength) {
        outVariant   = std::nullopt;
        outStrength  = 1.F;
        auto resolve = [&](std::optional<eBlurType> blurVariant, bool liquid, float blurMask, float blurStrength, float alpha) {
            outVariant            = blurVariant ? blurVariant : (liquid ? std::optional<eBlurType>{eBlurType::BLUR_LIQUID} : std::nullopt);
            const float blurScale = (!liquid && blurMask > 0.F) ? blurMask : blurStrength;
            outStrength           = alpha * std::clamp(blurScale, 0.F, 1.F);
        };
        switch (el->type()) {
            case EK_SURFACE: {
                const auto& d     = static_cast<const CSurfacePassElement*>(el)->m_data;
                const auto  ps    = Desktop::View::CWLSurface::fromResource(d.surface);
                const float alpha = d.alpha * d.fadeAlpha * (ps ? ps->m_alphaModifier : 1.F);
                resolve(d.blurVariant, d.liquid, d.blurMask, d.blurStrength, alpha);
                break;
            }
            case EK_TEXTURE: {
                const auto& d = static_cast<const CTexPassElement*>(el)->m_data;
                resolve(d.blurVariant, d.liquid, d.blurMask, d.blurStrength, d.a);
                break;
            }
            case EK_RECT: {
                outStrength = static_cast<const CRectPassElement*>(el)->m_data.blurA;
                break;
            }
            default: break;
        }
    }

    bool hasActiveRenderModif(const SRenderModifData& modif) {
        return modif.enabled && !modif.modifs.empty();
    }

    bool shouldThrottleOccludedWindow(const PHLWINDOW& win, const PHLMONITOR& mon) {
        if (!win || !mon)
            return false;

        if (win->m_ruleApplicator && win->m_ruleApplicator->renderUnfocused().valueOrDefault())
            return false;

        if ((win->sizeAnimation() && win->sizeAnimation()->isBeingAnimated()) || win->presentation().animatingIn())
            return false;

        if (g_pMissionControl && g_pMissionControl->isActive())
            return false;

        if (Screenshare::mgr() && (Screenshare::mgr()->isOutputBeingCaptured(mon) || Screenshare::mgr()->isWindowBeingCaptured(win)))
            return false;

        if (win->m_monitor != mon)
            return false;

        const CBox winBox = win->getWindowMainSurfaceBox();
        const CBox monBox = {mon->m_position, mon->m_size};
        if (winBox.x < monBox.x || winBox.y < monBox.y || winBox.x + winBox.w > monBox.x + monBox.w || winBox.y + winBox.h > monBox.y + monBox.h)
            return false;

        return true;
    }

    struct SBelowBackdropEntry {
        size_t   index = 0;
        CBox     physBB;
        uint64_t baseHash              = 0;
        bool     unbounded             = false;
        bool     cacheable             = false;
        bool     needsSelfBackdropHash = false;
    };

    bool prepareBelowBackdropEntry(SBelowBackdropEntry& out, size_t index, IPassElement* el, CRenderContext& ctx, const PHLMONITOR& pMonitor, bool belowRenderModif) {
        out.index = index;
        if (belowRenderModif) {
            out.unbounded = true;
            out.cacheable = false;
            return true;
        }

        const auto type = el->type();
        uint64_t   h    = BH::SEED;
        switch (type) {
            case EK_BORDER: {
                const auto* border = static_cast<const CBorderPassElement*>(el);
                out.physBB         = border->m_data.box.copy().expand(std::ceil(border->m_data.borderSize * pMonitor->m_scale) + 2.0);
                BH::mix(h, sc<uint64_t>(EK_BORDER));
                BH::mixBox(h, border->m_data.box);
                BH::mix(h, sc<uint64_t>(border->m_data.borderSize));
                BH::mixRadii(h, border->m_data.round);
                BH::mixRadii(h, border->m_data.outerRound);
                BH::mixFloat(h, border->m_data.roundingPower);
                BH::mixFloat(h, border->m_data.a);
                BH::mixGradient(h, border->m_data.grad1);
                if (border->m_data.hasGrad2) {
                    BH::mix(h, 1ULL);
                    BH::mixFloat(h, border->m_data.lerp);
                    BH::mixGradient(h, border->m_data.grad2);
                }
                out.baseHash  = h;
                out.cacheable = true;
                return true;
            }
            case EK_SHADOW:
            case EK_INNER_GLOW: {
                uint64_t decoHash = 0;
                bool     visible  = false;
                if (type == EK_SHADOW) {
                    const auto* shadow = static_cast<const CShadowPassElement*>(el);
                    if (const auto deco = shadow->m_data.deco.lock())
                        visible = deco->peekBackdropFingerprint(pMonitor, shadow->m_data.a, shadow->m_data.presentation, out.physBB, decoHash);
                } else {
                    const auto* glow = static_cast<const CInnerGlowPassElement*>(el);
                    if (const auto deco = glow->m_data.deco.lock())
                        visible = deco->peekBackdropFingerprint(pMonitor, glow->m_data.a, glow->m_data.presentation, out.physBB, decoHash);
                }
                if (!visible)
                    return false;
                BH::mix(h, sc<uint64_t>(type));
                BH::mix(h, decoHash);
                out.baseHash  = h;
                out.cacheable = true;
                return true;
            }
            case EK_CLEAR: {
                const auto* clr = static_cast<const CClearPassElement*>(el);
                BH::mix(h, sc<uint64_t>(EK_CLEAR));
                BH::mixColor(h, clr->m_data.color);
                out.unbounded = true;
                out.baseHash  = h;
                out.cacheable = true;
                return true;
            }
            default: break;
        }

        const auto bb = el->boundingBox(ctx);
        if (!bb) {
            out.unbounded = true;
            out.cacheable = false;
            return true;
        }
        out.physBB = bb->copy().scale(pMonitor->m_scale);

        BH::mix(h, sc<uint64_t>(type));
        auto mixSurfaceState = [&](const SP<CWLSurfaceResource>& surfRes) {
            if (!surfRes)
                return;
            BH::mix(h, surfRes->commitSerial());
            const auto& cur = surfRes->m_current;
            BH::mix(h, sc<uint64_t>(cur.transform));
            BH::mix(h, sc<uint64_t>(cur.scale));
            BH::mix(h, cur.viewport.hasSource ? 1ULL : 0ULL);
            if (cur.viewport.hasSource)
                BH::mixBox(h, cur.viewport.source);
            BH::mix(h,
                    sc<uint64_t>(cur.colorRepresentation.coefficients) | (sc<uint64_t>(cur.colorRepresentation.range) << 8) |
                        (sc<uint64_t>(cur.colorRepresentation.chromaLocation) << 16));
            if (const auto cm = surfRes->m_colorManagement.lock(); cm && cm->hasImageDescription()) {
                const auto& desc = cm->imageDescription();
                BH::mix(h, reinterpret_cast<uintptr_t>(&desc));
                BH::mix(h, sc<uint64_t>(desc.transferFunction) | (sc<uint64_t>(desc.primariesNamed) << 8));
                BH::mixFloat(h, desc.transferFunctionPower);
            }
        };
        switch (type) {
            case EK_RECT: {
                const auto* rect = static_cast<const CRectPassElement*>(el);
                BH::mixBox(h, rect->m_data.box);
                BH::mixBox(h, rect->m_data.clipBox);
                BH::mixColor(h, rect->m_data.color);
                BH::mixRadii(h, rect->m_data.round);
                BH::mixFloat(h, rect->m_data.roundingPower);
                BH::mix(h, rect->m_data.blur ? 1ULL : 0ULL);
                out.baseHash              = h;
                out.cacheable             = true;
                out.needsSelfBackdropHash = rect->m_data.blur;
                return true;
            }
            case EK_TEXTURE: {
                const auto* tex = static_cast<const CTexPassElement*>(el);
                BH::mix(h, reinterpret_cast<uintptr_t>(tex->m_data.tex.get()));
                if (tex->m_data.tex)
                    BH::mix(h, sc<uint64_t>(tex->m_data.tex->m_transform));
                mixSurfaceState(tex->m_data.surface);
                BH::mixBox(h, tex->m_data.box);
                BH::mixBox(h, tex->m_data.clipBox);
                BH::mixFloat(h, tex->m_data.a);
                BH::mixFloat(h, tex->m_data.overallA);
                BH::mixRadii(h, tex->m_data.round);
                BH::mixFloat(h, tex->m_data.roundingPower);
                BH::mix(h, (tex->m_data.blur ? 1ULL : 0ULL) | (tex->m_data.cmBackToSRGB ? 2ULL : 0ULL));
                out.baseHash              = h;
                out.cacheable             = true;
                out.needsSelfBackdropHash = tex->m_data.blur;
                return true;
            }
            case EK_SURFACE: {
                auto*       surf = static_cast<CSurfacePassElement*>(el);
                const auto& d    = surf->m_data;
                BH::mix(h, reinterpret_cast<uintptr_t>(d.surface.get()));
                BH::mix(h, reinterpret_cast<uintptr_t>(d.texture.get()));
                if (d.texture)
                    BH::mix(h, sc<uint64_t>(d.texture->m_transform));
                mixSurfaceState(d.surface);
                BH::mixBox(h, surf->getTexBox());
                BH::mixBox(h, d.clipBox);
                BH::mixFloat(h, d.alpha);
                BH::mixFloat(h, d.fadeAlpha);
                if (auto ps = Desktop::View::CWLSurface::fromResource(d.surface)) {
                    BH::mixFloat(h, ps->m_alphaModifier);
                    BH::mixFloat(h, ps->m_overallOpacity);
                }
                if (d.pWindow) {
                    BH::mixFloat(h, d.pWindow->presentation().dimPercent());
                    BH::mixFloat(h, d.pWindow->presentation().notRespondingTint());
                }
                BH::mixRadii(h, d.rounding);
                BH::mixFloat(h, d.roundingPower);
                BH::mix(h, (d.blur ? 1ULL : 0ULL) | (d.liquid ? 2ULL : 0ULL) | (d.useBlurShapes ? 4ULL : 0ULL) | (d.dontRound ? 8ULL : 0ULL));
                BH::mixFloat(h, d.blurMask);
                if (d.useBlurShapes) {
                    BH::mix(h, sc<uint64_t>(d.blurShapes.size()));
                    for (const auto& sh : d.blurShapes) {
                        BH::mixBox(h, sh.box);
                        BH::mixRadii(h, sh.radius);
                        BH::mixFloat(h, sh.alpha);
                    }
                }
                out.baseHash              = h;
                out.cacheable             = true;
                out.needsSelfBackdropHash = surf->needsLiveBlurCached;
                return true;
            }
            default: {
                out.cacheable = false;
                return true;
            }
        }
    }
}

bool CRenderPass::empty() const {
    return false;
}

bool CRenderPass::single() const {
    return m_passElements.size() == 1;
}

bool CRenderPass::needsLiveBlur(CRenderContext& ctx) {
    return std::ranges::any_of(m_passElements, [&ctx](const auto& el) { return el.element->needsLiveBlur(ctx); });
}

bool CRenderPass::needsPrecomputeBlur(CRenderContext& ctx) {
    return std::ranges::any_of(m_passElements, [&ctx](const auto& el) { return el.element->needsPrecomputeBlur(ctx); });
}

void CRenderPass::add(UP<IPassElement>&& el) {
    m_passElements.emplace_back(SPassElementData{.element = std::move(el)});
}

void CRenderPass::simplify(CRenderContext& ctx, bool willBlur) {
    const auto  pMonitor   = ctx.m_data.pMonitor;
    static auto PDEBUGPASS = CConfigValue<Config::BOOL>("debug:pass");

    // TODO: use precompute blur for instances where there is nothing in between

    const CBox    monitorBounds = {{}, pMonitor->m_transformedSize};
    const CRegion initialDamage = m_damage.copy().intersect(monitorBounds);
    CRegion       newDamage     = initialDamage.copy();
    CRegion       occludedAbove;

    for (auto& el : m_passElements | std::views::reverse) {
        auto       bb1 = el.element->boundingBox(ctx);
        const auto bb  = bb1 ? std::optional<CBox>{pixelBoxForLogical(*bb1, pMonitor->m_scale)} : std::nullopt;
        if (bb && el.element->type() == EK_SURFACE) {
            CRegion visible{*bb};
            visible.intersect(monitorBounds);
            visible.subtract(occludedAbove);
            el.occluded = visible.empty();
        }

        if (newDamage.empty() && !el.element->undiscardable(ctx)) {
            el.discard = true;
            if (!el.occluded) {
                auto opaque = scaleOpaqueRegion(el.element->opaqueRegion(ctx), pMonitor->m_scale);
                if (!opaque.empty())
                    occludedAbove.add(opaque);
            }
            continue;
        }

        if (!bb || newDamage.empty()) {
            el.elementDamage = newDamage;
            continue;
        }

        // drop if empty
        if (CRegion copy = newDamage.copy(); copy.intersect(*bb).empty()) {
            el.discard = true;
            if (!el.occluded) {
                auto opaque = scaleOpaqueRegion(el.element->opaqueRegion(ctx), pMonitor->m_scale);
                if (!opaque.empty())
                    occludedAbove.add(opaque);
            }
            continue;
        }

        el.elementDamage = newDamage;

        if (willBlur && el.element->needsLiveBlurCached) {
            auto visibleBlur = elementLiveBlurPixelRegion(el.element.get(), ctx, pMonitor->m_scale);
            visibleBlur.intersect(newDamage);
            if (!visibleBlur.empty()) {
                Render::renderer()->expandBlurDamage(ctx, visibleBlur, 2.F);
                visibleBlur.intersect(monitorBounds);
                newDamage.add(visibleBlur.copy().intersect(initialDamage));
            }
        }

        auto opaque = scaleOpaqueRegion(el.element->opaqueRegion(ctx), pMonitor->m_scale);
        if (!opaque.empty()) {
            newDamage.subtract(opaque);
            occludedAbove.add(opaque);
            if (*PDEBUGPASS)
                m_occludedRegions.emplace_back(opaque);
        }
    }

    if (*PDEBUGPASS) {
        for (auto& el2 : m_passElements) {
            if (!el2.element->needsLiveBlurCached)
                continue;

            auto blurReg = elementLiveBlurPixelRegion(el2.element.get(), ctx, pMonitor->m_scale);
            if (!blurReg.empty())
                m_totalLiveBlurRegion.add(blurReg);
        }
    }
}

void CRenderPass::clear() {
    m_passElements.clear();
    m_damage.clear();
    m_occludedRegions.clear();
    m_totalLiveBlurRegion.clear();
}

void CRenderPass::planBackdropScopes(CRenderContext& ctx) {
    struct SScopeTrack {
        bool    hadDrawBeforeBlur = false;
        int     blurCount         = 0;
        CRegion pendingBlur;
    };

    CBackdropScopePlanner    planner;
    std::vector<SScopeTrack> tracks;
    const CBox               bounds = {{}, ctx.m_data.pMonitor->m_transformedSize};

    for (auto& el : m_passElements) {
        if (el.element->type() != EK_BACKDROP_SCOPE) {
            if (el.discard || el.elementDamage.empty())
                continue;

            if (el.element->needsLiveBlurCached) {
                auto reg = elementLiveBlurRegion(el.element.get(), ctx);
                if (!reg.empty()) {
                    reg.scale(ctx.m_data.pMonitor->m_scale);
                    reg.intersect(el.elementDamage);
                    if (!reg.empty() && !tracks.empty()) {
                        auto& top = tracks.back();
                        top.blurCount++;
                        top.pendingBlur.add(reg);
                        if (top.hadDrawBeforeBlur || top.blurCount > 1) {
                            planner.addLiveBlur(top.pendingBlur);
                            top.pendingBlur.clear();
                        }
                    }
                }
            } else if (!tracks.empty()) {
                const auto type = el.element->type();
                if (type != EK_HINTS && type != EK_PRE_BLUR)
                    tracks.back().hadDrawBeforeBlur = true;
            }
            continue;
        }

        const auto marker = sc<CBackdropScopePassElement*>(el.element.get());
        const auto scope  = marker->scope();
        RASSERT(scope, "Backdrop scope marker has no scope");

        if (marker->action() == CBackdropScopePassElement::eAction::BEGIN) {
            planner.begin(scope);
            tracks.emplace_back();
        } else {
            planner.end(scope, bounds);
            tracks.pop_back();
        }
    }

    RASSERT(planner.empty(), "Unclosed backdrop scope marker");
}

CRegion CRenderPass::render(CRenderContext& ctx, const CRegion& damage_) {
    const auto  pMonitor   = ctx.m_data.pMonitor;
    static auto PDEBUGPASS = CConfigValue<Config::BOOL>("debug:pass");

    // single pass: cache blur results and gather aggregate info
    const CBox           monBounds = {{}, pMonitor->m_transformedSize};
    bool                 willBlur = false, willDisableSimplification = false, willPrecomputeBlur = false, requiresFullDamage = false, conditionalPreBlur = false;
    CRegion              blurRegion;
    std::vector<CRegion> elBlurRegions;
    elBlurRegions.resize(m_passElements.size());
    for (size_t i = 0; i < m_passElements.size(); ++i) {
        auto& el                              = m_passElements[i];
        el.element->needsLiveBlurCached       = el.element->needsLiveBlur(ctx);
        el.element->needsPrecomputeBlurCached = el.element->needsPrecomputeBlur(ctx);

        if (el.element->needsLiveBlurCached) {
            auto blurReg = elementLiveBlurPixelRegion(el.element.get(), ctx, pMonitor->m_scale);
            blurReg.intersect(monBounds);
            if (!blurReg.empty()) {
                willBlur = true;
                blurRegion.add(blurReg);
                elBlurRegions[i] = std::move(blurReg);
            } else {
                el.element->needsLiveBlurCached = false;
            }
        }

        if (el.element->needsPrecomputeBlurCached)
            willPrecomputeBlur = true;

        if (ctx.readOnlyEffects() && el.element->type() == EK_PRE_BLUR) {
            conditionalPreBlur = true;
            continue;
        }

        if (el.element->disableSimplification(ctx))
            willDisableSimplification = true;

        if (el.element->requiresFullDamage(ctx))
            requiresFullDamage = true;
    }

    if (conditionalPreBlur && willPrecomputeBlur) {
        willDisableSimplification = true;
        requiresFullDamage        = true;
    }

    m_damage = *PDEBUGPASS ? CRegion{CBox{{}, {INT32_MAX, INT32_MAX}}} : requiresFullDamage ? CRegion{monBounds} : damage_.copy();
    if (*PDEBUGPASS) {
        m_occludedRegions.clear();
        m_totalLiveBlurRegion = CRegion{};
    }

    if (m_damage.empty()) {
        ctx.m_data.damage      = m_damage;
        ctx.m_data.finalDamage = m_damage;
        return m_damage;
    }

    if (!*PDEBUGPASS && m_debugData.present)
        m_debugData = {false};
    else if (*PDEBUGPASS && !m_debugData.present) {
        m_debugData.present           = true;
        m_debugData.keyboardFocusText = Render::renderer()->renderText("keyboard", Colors::WHITE, 12);
        m_debugData.pointerFocusText  = Render::renderer()->renderText("pointer", Colors::WHITE, 12);
        m_debugData.lastWindowText    = Render::renderer()->renderText("lastWindow", Colors::WHITE, 12);
    }

    auto computeBackdropHashes = [&]() -> std::vector<uint64_t> {
        std::vector<uint64_t> hashes;
        if (!willBlur || ctx.readOnlyEffects() || ctx.m_mode != RENDER_MODE_NORMAL || hasActiveRenderModif(ctx.m_data.renderModif) || !pMonitor)
            return hashes;

        const auto mon = pMonitor.lock();
        struct SBlurTarget {
            size_t index = 0;
            CBox   queryBox;
        };

        std::vector<SBlurTarget> blurTargets;
        bool                     activeRenderModif = false;

        for (size_t i = 0; i < m_passElements.size(); ++i) {
            const auto& el = m_passElements[i];
            if (el.element->type() == EK_HINTS) {
                const auto* hints = static_cast<const CRendererHintsPassElement*>(el.element.get());
                if (hints->m_data.renderModif.has_value())
                    activeRenderModif = hasActiveRenderModif(*hints->m_data.renderModif);
                continue;
            }
            if (activeRenderModif || !el.element->needsLiveBlurCached || elBlurRegions[i].empty())
                continue;

            CRegion queryReg = elBlurRegions[i].copy();
            Render::renderer()->expandBlurDamage(ctx, queryReg);
            queryReg.intersect(monBounds);
            if (queryReg.empty())
                continue;

            blurTargets.push_back({.index = i, .queryBox = queryReg.getExtents()});
        }

        if (blurTargets.empty())
            return hashes;

        hashes.assign(m_passElements.size(), 0);
        const size_t                     lastBlurIdx = blurTargets.back().index;
        std::vector<SBelowBackdropEntry> belowEntries;
        belowEntries.reserve(lastBlurIdx);

        // Hash all elements below regardless of partial-damage culling so shifting damage keeps cache keys stable.
        bool belowRenderModif = false;
        for (size_t j = 0; j < lastBlurIdx; ++j) {
            const auto& below = m_passElements[j];
            const auto  btype = below.element->type();
            if (btype == EK_HINTS) {
                const auto* hints = static_cast<const CRendererHintsPassElement*>(below.element.get());
                if (hints->m_data.renderModif.has_value())
                    belowRenderModif = hasActiveRenderModif(*hints->m_data.renderModif);
                continue;
            }
            if (btype == EK_BACKDROP_SCOPE || btype == EK_PRE_BLUR)
                continue;

            SBelowBackdropEntry entry;
            if (prepareBelowBackdropEntry(entry, j, below.element.get(), ctx, mon, belowRenderModif))
                belowEntries.push_back(entry);
        }

        for (const auto& target : blurTargets) {
            uint64_t h         = BH::SEED;
            bool     cacheable = true;
            for (const auto& entry : belowEntries) {
                if (entry.index >= target.index)
                    break;
                if (!entry.unbounded && entry.physBB.intersection(target.queryBox).empty())
                    continue;
                if (!entry.cacheable) {
                    cacheable = false;
                    break;
                }
                BH::mix(h, entry.baseHash);
                if (entry.needsSelfBackdropHash) {
                    const uint64_t selfHash = hashes[entry.index];
                    if (selfHash == 0) {
                        cacheable = false;
                        break;
                    }
                    BH::mix(h, selfHash);
                }
            }
            if (cacheable)
                hashes[target.index] = h ? h : 1ULL;
        }
        return hashes;
    };

    std::vector<uint64_t> backdropHashes;
    if (willBlur && !*PDEBUGPASS) {
        // Expand damage before intersecting so damage adjacent to blur/refraction updates its edges.
        CRegion affectedBlur = m_damage.copy();
        Render::renderer()->expandBlurDamage(ctx, affectedBlur);
        affectedBlur.intersect(blurRegion);

        if (!affectedBlur.empty()) {
            backdropHashes = computeBackdropHashes();

            // Subtract opaque occluders above each live-blurred element to match simplify().
            const bool           canSimplify = !ctx.m_data.noSimplify && !willDisableSimplification;
            std::vector<CRegion> visibleBlurRegions(m_passElements.size());
            CRegion              occludedAbove;
            for (size_t idx = m_passElements.size(); idx-- > 0;) {
                auto& el = m_passElements[idx];
                if (!elBlurRegions[idx].empty())
                    visibleBlurRegions[idx] = canSimplify ? elBlurRegions[idx].copy().subtract(occludedAbove) : elBlurRegions[idx];
                if (canSimplify) {
                    auto opaque = scaleOpaqueRegion(el.element->opaqueRegion(ctx), pMonitor->m_scale);
                    if (!opaque.empty())
                        occludedAbove.add(opaque);
                }
            }

            // On a blur cache miss, expand to the element's full visible blur region so partial
            // damage doesn't sample stale foreground pixels from currentFB across the boundary.
            CRegion           expandedAffected;
            std::vector<bool> expandedEl(m_passElements.size(), false);
            bool              grew = true;
            while (grew) {
                grew             = false;
                expandedAffected = affectedBlur.copy();
                Render::renderer()->expandBlurDamage(ctx, expandedAffected, 1.5F);
                expandedAffected.expand(8.F);

                for (size_t i = 0; i < m_passElements.size(); ++i) {
                    if (expandedEl[i] || visibleBlurRegions[i].empty())
                        continue;
                    if (affectedBlur.copy().intersect(visibleBlurRegions[i]).empty())
                        continue;

                    const uint64_t           hash = backdropHashes.empty() ? 0 : backdropHashes[i];
                    std::optional<eBlurType> variant;
                    float                    strength = 1.F;
                    elementBlurCacheParams(m_passElements[i].element.get(), variant, strength);

                    CRegion checkReg = expandedAffected.copy().intersect(visibleBlurRegions[i]);
                    if (hash != 0 && Render::renderer()->hasCachedBlurBackdrop(ctx, variant, hash, strength, checkReg))
                        continue;

                    expandedEl[i] = true;
                    affectedBlur.add(visibleBlurRegions[i]);
                    grew = true;
                }
            }

            ctx.m_data.finalDamage = affectedBlur.copy().add(m_damage);
            m_damage               = expandedAffected.add(m_damage);
        } else {
            ctx.m_data.finalDamage = m_damage;
        }
    } else {
        ctx.m_data.finalDamage = m_damage;
        if (willBlur)
            backdropHashes = computeBackdropHashes();
    }

    if (ctx.m_data.noSimplify || willDisableSimplification) {
        for (auto& el : m_passElements) {
            el.elementDamage = m_damage;
            el.occluded      = false;
        }
    } else
        simplify(ctx, willBlur);

    if (ctx.m_mode == RENDER_MODE_NORMAL && !ctx.readOnlyEffects() && pMonitor) {
        const auto mon = pMonitor.lock();
        for (const auto& el : m_passElements) {
            if (el.element->type() != EK_SURFACE)
                continue;
            const auto& d = static_cast<const CSurfacePassElement*>(el.element.get())->m_data;
            if (d.mainSurface && d.pWindow && !d.popup && d.pWindow->m_monitor == mon)
                d.pWindow->m_occluded = el.occluded && shouldThrottleOccludedWindow(d.pWindow, mon);
        }
    }

    planBackdropScopes(ctx);

    if (ctx.sceneResources())
        ctx.sceneResources()->setBlurQueued(willPrecomputeBlur);
    else if (ctx.m_data.pMonitor)
        ctx.m_data.pMonitor->m_blurFBShouldRender = willPrecomputeBlur;

    if (m_passElements.empty())
        return {};

    const bool providerIsAnimated = Render::renderer()->blurProviderIsAnimated(ctx);
    CRegion    animatedBlurDamage;
    bool       usesPrecomputedBlur = false;

    if (ctx.m_mode == RENDER_MODE_NORMAL && !ctx.readOnlyEffects() && pMonitor)
        Render::GL::pruneLiquidRecentBoxes(pMonitor.lock(), m_damage);

    for (size_t i = 0; i < m_passElements.size(); ++i) {
        auto& el = m_passElements[i];
        if (el.discard) {
            if (el.occluded && ctx.m_mode == RENDER_MODE_NORMAL && !ctx.readOnlyEffects() && el.element->type() == EK_SURFACE) {
                const auto& d = static_cast<const CSurfacePassElement*>(el.element.get())->m_data;
                if (d.pWindow && !d.popup && d.surface && pMonitor && shouldThrottleOccludedWindow(d.pWindow, pMonitor.lock())) {
                    if (!ctx.m_blockSurfaceFeedback)
                        d.surface->presentFeedback(d.when, pMonitor.lock(), true, false);
                    continue;
                }
            }
            el.element->discard(ctx);
            continue;
        }

        ctx.m_data.damage  = el.elementDamage;
        ctx.m_backdropHash = backdropHashes.empty() ? 0 : backdropHashes[i];
        Render::renderer()->draw(ctx, el.element, el.elementDamage);
        ctx.m_backdropHash = 0;

        if (!providerIsAnimated || (!el.element->needsLiveBlurCached && !el.element->needsPrecomputeBlurCached))
            continue;

        const auto BB = el.element->boundingBox(ctx);
        if (!BB)
            animatedBlurDamage.add(CBox{{}, pMonitor->m_transformedSize});
        else {
            auto box = BB->copy().scale(pMonitor->m_scale);
            ctx.m_data.renderModif.applyToBox(box);
            animatedBlurDamage.add(pixelBoxForLogical(box, 1.0));
        }

        usesPrecomputedBlur = usesPrecomputedBlur || el.element->needsPrecomputeBlurCached;
    }

    animatedBlurDamage.intersect(CBox{{}, pMonitor->m_transformedSize});
    Render::renderer()->scheduleFrameForAnimatedBlur(ctx, animatedBlurDamage, usesPrecomputedBlur);

    if (*PDEBUGPASS) {
        renderDebugData(ctx);
        if (!ctx.readOnlyEffects())
            EventLoop::mgr()->doLater([] {
                for (auto& m : State::monitorState()->monitors()) {
                    Render::renderer()->damageMonitor(m);
                }
            });
    }

    ctx.m_data.damage = m_damage;
    return m_damage;
}

void CRenderPass::renderDebugData(CRenderContext& ctx) {
    const auto pMonitor = ctx.m_data.pMonitor;
    CBox       box      = {{}, pMonitor->m_transformedSize};
    for (const auto& rg : m_occludedRegions) {
        Render::renderer()->draw(ctx, CRectPassElement::SRectData{.box = box, .color = Colors::RED.modifyA(0.1F)}, rg);
    }

    Render::renderer()->draw(ctx, CRectPassElement::SRectData{.box = box, .color = Colors::GREEN.modifyA(0.1F)}, m_totalLiveBlurRegion);

    std::unordered_map<CWLSurfaceResource*, float> offsets;

    // render focus stuff
    auto renderHLSurface = [&ctx, &offsets, pMonitor, this](SP<ITexture> texture, SP<CWLSurfaceResource> surface, const CHyprColor& color) {
        if (!surface || !texture)
            return;

        auto hlSurface = Desktop::View::CWLSurface::fromResource(surface);
        if (!hlSurface)
            return;

        auto bb = hlSurface->getSurfaceBoxGlobal();

        if (!bb.has_value())
            return;

        CBox box = bb->copy().translate(-pMonitor->m_position).scale(pMonitor->m_scale);

        if (box.intersection(CBox{{}, pMonitor->m_size}).empty())
            return;

        Render::renderer()->draw(ctx, CRectPassElement::SRectData{.box = box, .color = color}, m_damage);

        if (offsets.contains(surface.get()))
            box.translate(Vector2D{0.F, offsets[surface.get()]});
        else
            offsets[surface.get()] = 0;

        box = {box.pos(), texture->m_size};

        Render::renderer()->draw(ctx,
                                 CRectPassElement::SRectData{
                                     .box   = box,
                                     .color = color,
                                     .round = std::min(5.0, box.size().y),
                                 },
                                 m_damage);

        Render::renderer()->draw(ctx, CTexPassElement::SRenderData{.tex = texture, .box = box}, m_damage);

        offsets[surface.get()] += texture->m_size.y;
    };

    renderHLSurface(m_debugData.keyboardFocusText, Seat::mgr()->m_state.keyboardFocus.lock(), Colors::PURPLE.modifyA(0.1F));
    renderHLSurface(m_debugData.pointerFocusText, Seat::mgr()->m_state.pointerFocus.lock(), Colors::ORANGE.modifyA(0.1F));
    if (Desktop::focusState()->window())
        renderHLSurface(m_debugData.lastWindowText, Desktop::focusState()->window()->wlSurface()->resource(), Colors::LIGHT_BLUE.modifyA(0.1F));

    if (Seat::mgr()->m_state.pointerFocus) {
        if (Seat::mgr()->m_state.pointerFocus->m_current.effectiveInputRegion().getExtents().size() != Seat::mgr()->m_state.pointerFocus->m_current.size) {
            auto hlSurface = Desktop::View::CWLSurface::fromResource(Seat::mgr()->m_state.pointerFocus.lock());
            if (hlSurface) {
                auto BOX = hlSurface->getSurfaceBoxGlobal();
                if (BOX) {
                    Render::renderer()->draw(ctx, CRectPassElement::SRectData{.box = box, .color = CHyprColor{0.8F, 0.8F, 0.2F, 0.4F}}, m_damage);
                }
            }
        }
    }

    const auto DISCARDED_ELEMENTS = std::ranges::count_if(m_passElements, [](const auto& e) { return e.discard; });
    auto       tex                = Render::renderer()->renderText(std::format("occlusion layers: {}\npass elements: {} ({} discarded)\nviewport: {:X0}", m_occludedRegions.size(),
                                                                               m_passElements.size(), DISCARDED_ELEMENTS, pMonitor->m_transformedSize),
                                                                   Colors::WHITE, 12);

    if (tex)
        Render::renderer()->draw(ctx,
                                 CTexPassElement::SRenderData{
                                     .tex = tex,
                                     .box = CBox{{0.F, pMonitor->m_size.y - tex->m_size.y}, tex->m_size}.scale(pMonitor->m_scale),
                                 },
                                 m_damage);

    std::string passStructure;
    auto        yn   = [](const bool val) -> const char* { return val ? "yes" : "no"; };
    auto        tick = [](const bool val) -> const char* { return val ? "✔" : "✖"; };
    for (const auto& el : m_passElements | std::views::reverse) {
        passStructure += std::format("{} {} (bb: {} op: {}, pb: {}, lb: {})\n", tick(!el.discard), el.element->passName(), yn(el.element->boundingBox(ctx).has_value()),
                                     yn(!el.element->opaqueRegion(ctx).empty()), yn(el.element->needsPrecomputeBlurCached), yn(el.element->needsLiveBlurCached));
    }

    if (!passStructure.empty())
        passStructure.pop_back();

    tex = Render::renderer()->renderText(passStructure, Colors::WHITE, 12);
    if (tex)
        Render::renderer()->draw(ctx,
                                 CTexPassElement::SRenderData{
                                     .tex = tex,
                                     .box = CBox{{pMonitor->m_size.x - tex->m_size.x, pMonitor->m_size.y - tex->m_size.y}, tex->m_size}.scale(pMonitor->m_scale),
                                 },
                                 m_damage);
}

void CRenderPass::removeAllOfType(const std::string& type) {
    std::erase_if(m_passElements, [&type](const auto& e) { return e.element->passName() == type; });
}
