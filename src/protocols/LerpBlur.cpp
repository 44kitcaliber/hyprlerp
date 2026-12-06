#include "LerpBlur.hpp"
#include "../desktop/view/WLSurface.hpp"
#include "../render/Renderer.hpp"
#include "core/Compositor.hpp"

#include <algorithm>
#include <cmath>
#include <wayland-server.h>

static bool decodeVariant(lerpBlurSurfaceV1Variant v, bool& outDisabled, std::optional<Render::eBlurType>& outVariant) {
    outDisabled = false;
    outVariant.reset();

    switch (v) {
        case LERP_BLUR_SURFACE_V1_VARIANT_DEFAULT: return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_NONE: outDisabled = true; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_KAWASE: outVariant = Render::eBlurType::BLUR_DUAL_KAWASE; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_FROST: outVariant = Render::eBlurType::BLUR_FROST; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_RIPPLE: outVariant = Render::eBlurType::BLUR_RIPPLE; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_DROPS: outVariant = Render::eBlurType::BLUR_DROPS; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_WATER: outVariant = Render::eBlurType::BLUR_WATER; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_FLUID_JAR: outVariant = Render::eBlurType::BLUR_FLUID_JAR; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_PRISM: outVariant = Render::eBlurType::BLUR_PRISM; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_HEAT_SHIMMER: outVariant = Render::eBlurType::BLUR_HEAT_SHIMMER; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_ACRYLIC: outVariant = Render::eBlurType::BLUR_ACRYLIC; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_AURORA: outVariant = Render::eBlurType::BLUR_AURORA; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_HAZE: outVariant = Render::eBlurType::BLUR_HAZE; return true;
        case LERP_BLUR_SURFACE_V1_VARIANT_LIQUID: outVariant = Render::eBlurType::BLUR_LIQUID; return true;
    }

    return false;
}

static std::optional<float> optionalFixed(wl_fixed_t value, float hi) {
    const double V = wl_fixed_to_double(value);
    if (V < 0.0)
        return std::nullopt;
    return std::clamp(sc<float>(V), 0.F, hi);
}

Render::SLiquidMaterial decodeMaterial(wl_fixed_t tint, uint32_t tintColor, wl_fixed_t saturation, wl_fixed_t rim, wl_fixed_t grain, wl_fixed_t bezel) {
    Render::SLiquidMaterial m;
    m.tint       = optionalFixed(tint, 1.F);
    m.saturation = optionalFixed(saturation, 2.F);
    m.rim        = optionalFixed(rim, 2.F);
    m.grain      = optionalFixed(grain, 1.F);
    m.bezelWidth = optionalFixed(bezel, 512.F);
    if ((tintColor >> 24) != 0)
        m.tintColor = CHyprColor(sc<uint64_t>(tintColor));
    return m;
}

bool decodeLens(Render::SLiquidMaterial& m, wl_fixed_t blur, wl_fixed_t thickness, wl_fixed_t dispersion, uint32_t profile) {
    if (profile > LERP_BLUR_SURFACE_V1_PROFILE_SQUIRCLE)
        return false;
    m.blur       = optionalFixed(blur, 256.F);
    m.thickness  = optionalFixed(thickness, 256.F);
    m.dispersion = optionalFixed(dispersion, 0.5F);
    m.profile    = sc<Render::eLiquidProfile>(profile);
    return true;
}

static bool decodeMode(lerpBlurSurfaceV1Mode m, Render::eBlurMode& outMode) {
    switch (m) {
        case LERP_BLUR_SURFACE_V1_MODE_NORMAL: outMode = Render::eBlurMode::BLUR_MODE_NORMAL; return true;
        case LERP_BLUR_SURFACE_V1_MODE_MASK: outMode = Render::eBlurMode::BLUR_MODE_MASK; return true;
        case LERP_BLUR_SURFACE_V1_MODE_LIQUID_KEY: outMode = Render::eBlurMode::BLUR_MODE_LIQUID_KEY; return true;
        case LERP_BLUR_SURFACE_V1_MODE_SHAPES: outMode = Render::eBlurMode::BLUR_MODE_SHAPES; return true;
    }

    return false;
}

CLerpBlurSurface::CLerpBlurSurface(SP<CLerpBlurSurfaceV1> resource, SP<CWLSurfaceResource> surface) : m_surface(surface) {
    setResource(std::move(resource));
}

bool CLerpBlurSurface::good() const {
    return m_resource && m_resource->resource();
}

void CLerpBlurSurface::setResource(SP<CLerpBlurSurfaceV1> resource) {
    m_resource = std::move(resource);

    if UNLIKELY (!m_resource || !m_resource->resource())
        return;

    m_resource->setDestroy([this](CLerpBlurSurfaceV1*) { destroy(); });
    m_resource->setOnDestroy([this](CLerpBlurSurfaceV1*) { destroy(); });

    m_resource->setSetVariant([this](CLerpBlurSurfaceV1*, lerpBlurSurfaceV1Variant variant) {
        if UNLIKELY (!m_surface) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_SURFACE_DESTROYED, "set_variant called for destroyed wl_surface");
            return;
        }

        bool                             disabled = false;
        std::optional<Render::eBlurType> decoded;
        if UNLIKELY (!decodeVariant(variant, disabled, decoded)) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_INVALID_VARIANT, "unknown blur variant");
            return;
        }

        m_pendingDisabled = disabled;
        m_pendingVariant  = decoded;
        m_pendingDirty    = true;
    });

    m_resource->setSetMode([this](CLerpBlurSurfaceV1*, lerpBlurSurfaceV1Mode mode) {
        if UNLIKELY (!m_surface) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_SURFACE_DESTROYED, "set_mode called for destroyed wl_surface");
            return;
        }

        Render::eBlurMode decoded = Render::eBlurMode::BLUR_MODE_NORMAL;
        if UNLIKELY (!decodeMode(mode, decoded)) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_INVALID_MODE, "unknown blur mode");
            return;
        }

        m_pendingMode  = decoded;
        m_pendingDirty = true;
    });

    m_resource->setSetStrength([this](CLerpBlurSurfaceV1*, wl_fixed_t strength) {
        if UNLIKELY (!m_surface) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_SURFACE_DESTROYED, "set_strength called for destroyed wl_surface");
            return;
        }

        m_pendingStrength = std::clamp(sc<float>(wl_fixed_to_double(strength)), 0.F, 1.F);
        m_pendingDirty    = true;
    });

    m_resource->setClearShapes([this](CLerpBlurSurfaceV1*) {
        if UNLIKELY (!m_surface) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_SURFACE_DESTROYED, "clear_shapes called for destroyed wl_surface");
            return;
        }

        m_pendingShapes.clear();
        m_pendingDirty = true;
    });

    m_resource->setAddShape([this](CLerpBlurSurfaceV1*, wl_fixed_t x, wl_fixed_t y, wl_fixed_t w, wl_fixed_t h, wl_fixed_t r, wl_fixed_t a) {
        if UNLIKELY (!m_surface) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_SURFACE_DESTROYED, "add_shape called for destroyed wl_surface");
            return;
        }

        if (m_pendingShapes.size() >= Render::MAX_BLUR_SHAPES)
            return;

        constexpr double MAX_SHAPE_COORD = 32768.0;
        const double     fx              = wl_fixed_to_double(x);
        const double     fy              = wl_fixed_to_double(y);
        const double     fw              = wl_fixed_to_double(w);
        const double     fh              = wl_fixed_to_double(h);
        const float      fa              = std::clamp(sc<float>(wl_fixed_to_double(a)), 0.F, 1.F);
        if (fw <= 0.0 || fh <= 0.0 || fa <= 1e-4F || fx < -MAX_SHAPE_COORD || fx > MAX_SHAPE_COORD || fy < -MAX_SHAPE_COORD || fy > MAX_SHAPE_COORD || fw > MAX_SHAPE_COORD ||
            fh > MAX_SHAPE_COORD)
            return;

        const float maxRadius = sc<float>(0.5 * std::min(fw, fh));
        m_pendingShapes.push_back(Render::SBlurShape{
            .box      = CBox{fx, fy, fw, fh},
            .radius   = std::clamp(sc<float>(wl_fixed_to_double(r)), 0.F, maxRadius),
            .alpha    = fa,
            .material = m_pendingMaterial,
        });
        m_pendingDirty = true;
    });

    m_resource->setSetMaterial([this](CLerpBlurSurfaceV1*, wl_fixed_t tint, uint32_t tintColor, wl_fixed_t saturation, wl_fixed_t rim, wl_fixed_t grain, wl_fixed_t bezel) {
        if UNLIKELY (!m_surface) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_SURFACE_DESTROYED, "set_material called for destroyed wl_surface");
            return;
        }
        const auto M                 = decodeMaterial(tint, tintColor, saturation, rim, grain, bezel);
        m_pendingMaterial.tint       = M.tint;
        m_pendingMaterial.tintColor  = M.tintColor;
        m_pendingMaterial.saturation = M.saturation;
        m_pendingMaterial.rim        = M.rim;
        m_pendingMaterial.grain      = M.grain;
        m_pendingMaterial.bezelWidth = M.bezelWidth;
        m_pendingDirty               = true;
    });

    m_resource->setSetLens([this](CLerpBlurSurfaceV1*, wl_fixed_t blur, wl_fixed_t thickness, wl_fixed_t dispersion, uint32_t profile) {
        if UNLIKELY (!m_surface) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_SURFACE_DESTROYED, "set_lens called for destroyed wl_surface");
            return;
        }
        if (!decodeLens(m_pendingMaterial, blur, thickness, dispersion, profile)) {
            m_resource->error(LERP_BLUR_SURFACE_V1_ERROR_INVALID_PROFILE, "unknown refraction profile");
            return;
        }
        m_pendingDirty = true;
    });

    m_listeners.surfacePrecommit = m_surface->m_events.precommit.listen([this] { latchPending(); });
    m_listeners.surfaceCommitted = m_surface->m_events.commit.listen([this] {
        const auto surface = m_surface.lock();
        if (surface && surface->m_current.updated.bits.lerpBlur && surface->m_current.lerpBlur)
            applyCommitted(*surface->m_current.lerpBlur);
    });

    m_listeners.surfaceDestroyed = m_surface->m_events.destroy.listen([this] {
        if (!m_resource)
            PROTO::lerpBlur->destroyBlur(this);
    });
}

void CLerpBlurSurface::latchPending() {
    const auto surface = m_surface.lock();
    if (!surface || !m_pendingDirty)
        return;

    auto state      = makeShared<SLerpBlurCommit>();
    state->alive    = !!m_resource;
    state->disabled = m_pendingDisabled;
    state->variant  = m_pendingVariant;
    state->mode     = m_pendingMode;
    state->strength = m_pendingStrength;
    state->shapes   = m_pendingShapes;
    state->material = m_pendingMaterial;

    surface->m_pending.lerpBlur                = std::move(state);
    surface->m_pending.updated.bits.lerpBlur   = true;
    m_pendingDirty                             = false;
}

void CLerpBlurSurface::applyCommitted(const SLerpBlurCommit& state) {
    auto hlSurface = Desktop::View::CWLSurface::fromResource(m_surface.lock());
    if (!hlSurface)
        return;

    if (!state.alive) {
        hlSurface->m_backdrop = {};
        if (auto box = hlSurface->getSurfaceBoxGlobal(); box.has_value())
            Render::renderer()->damageBox(*box);
        // A new object may have taken over this surface since; only an orphan goes away.
        if (!m_resource)
            PROTO::lerpBlur->destroyBlur(this);
        return;
    }

    std::vector<Desktop::View::CWLSurface::SBackdropShape> nextShapes;
    nextShapes.reserve(state.shapes.size());
    for (const auto& sh : state.shapes)
        nextShapes.push_back({.box = sh.box, .radius = sh.radius, .alpha = sh.alpha, .material = sh.material});

    auto&      bd           = hlSurface->m_backdrop;
    const bool propsChanged = !bd.active || bd.disabled != state.disabled || bd.variant != state.variant || bd.mode != state.mode ||
        std::abs(bd.strength - state.strength) > 1e-4F || bd.material != state.material;
    const bool shapesChanged = bd.shapes != nextShapes;

    if (!propsChanged && !shapesChanged)
        return;

    const auto prevShapes = bd.shapes;

    bd.active   = true;
    bd.disabled = state.disabled;
    bd.variant  = state.variant;
    bd.mode     = state.mode;
    bd.strength = state.strength;
    bd.material = state.material;
    bd.shapes   = std::move(nextShapes);
    bd.commitRev++;

    Render::SLiquidMaterialReach reach;
    if (!bd.disabled) {
        liquidAddReach(reach, bd.material);
        for (const auto& sh : bd.shapes)
            liquidAddReach(reach, sh.material);
    }
    if (reach != m_reach) {
        m_reach = reach;
        PROTO::lerpBlur->updateReach();
    }

    if (state.mode == Render::eBlurMode::BLUR_MODE_LIQUID_KEY && !bd.disabled) {
        if (!bd.liquidMaskCache)
            bd.liquidMaskCache = makeShared<Render::SLiquidMaskCache>();
    } else if (bd.liquidMaskCache) {
        bd.liquidMaskCache->valid = false;
        bd.liquidMaskCache->finalFB.reset();
        bd.liquidMaskCache.reset();
    }

    if (auto box = hlSurface->getSurfaceBoxGlobal(); box.has_value()) {
        if (!propsChanged && bd.mode == Render::eBlurMode::BLUR_MODE_SHAPES) {
            CRegion dmg;
            for (const auto& sh : prevShapes) {
                CBox b = sh.box.copy().translate(box->pos()).expand(48.0).intersection(*box);
                if (b.width > 0.0 && b.height > 0.0)
                    dmg.add(b);
            }
            for (const auto& sh : bd.shapes) {
                CBox b = sh.box.copy().translate(box->pos()).expand(48.0).intersection(*box);
                if (b.width > 0.0 && b.height > 0.0)
                    dmg.add(b);
            }
            if (!dmg.empty())
                Render::renderer()->damageRegion(dmg);
        } else {
            Render::renderer()->damageBox(*box);
        }
    }
}

void CLerpBlurSurface::destroy() {
    m_resource.reset();
    m_pendingDisabled = false;
    m_pendingVariant.reset();
    m_pendingMode     = Render::eBlurMode::BLUR_MODE_NORMAL;
    m_pendingStrength = 1.F;
    m_pendingShapes.clear();
    m_pendingMaterial = {};
    m_pendingDirty    = true;
    if (m_reach != Render::SLiquidMaterialReach{}) {
        m_reach = {};
        PROTO::lerpBlur->updateReach();
    }
    if (!m_surface)
        PROTO::lerpBlur->destroyBlur(this);
}

CLerpBlurProtocol::CLerpBlurProtocol(const wl_interface* iface, const int& ver, const std::string& name) : IWaylandProtocol(iface, ver, name) {
    ;
}

void CLerpBlurProtocol::bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id) {
    auto manager = m_managers.emplace_back(makeUnique<CLerpBlurManagerV1>(client, ver, id)).get();
    manager->setOnDestroy([this](CLerpBlurManagerV1* m) { destroyManager(m); });
    manager->setDestroy([this](CLerpBlurManagerV1* m) { destroyManager(m); });

    manager->setGetBlur([this](CLerpBlurManagerV1* m, uint32_t id, wl_resource* surface) { getBlur(m, id, CWLSurfaceResource::fromResource(surface)); });
}

void CLerpBlurProtocol::destroyManager(CLerpBlurManagerV1* manager) {
    std::erase_if(m_managers, [&](const auto& p) { return p.get() == manager; });
}

void CLerpBlurProtocol::destroyBlur(CLerpBlurSurface* blur) {
    if (!blur)
        return;
    if (const auto IT = m_blurs.find(blur->m_surface); IT != m_blurs.end() && IT->second.get() == blur)
        m_blurs.erase(IT);
    else
        std::erase_if(m_blurs, [&](const auto& entry) { return entry.second.get() == blur; });
    updateReach();
}

void CLerpBlurProtocol::updateReach() {
    Render::SLiquidMaterialReach reach;
    for (const auto& [surface, blur] : m_blurs) {
        reach.blur       = std::max(reach.blur, blur->m_reach.blur);
        reach.thickness  = std::max(reach.thickness, blur->m_reach.thickness);
        reach.dispersion = std::max(reach.dispersion, blur->m_reach.dispersion);
    }
    Render::liquidMaterialReach() = reach;
}

void CLerpBlurProtocol::getBlur(CLerpBlurManagerV1* manager, uint32_t id, SP<CWLSurfaceResource> surface) {
    if UNLIKELY (!surface) {
        manager->error(-1, "Invalid surface");
        return;
    }

    CLerpBlurSurface* blur = nullptr;
    auto              iter = m_blurs.find(surface);

    if (iter != m_blurs.end()) {
        if (iter->second->m_resource) {
            LOG(Log::ERR, "LerpBlur already present for surface {:x}", (uintptr_t)surface.get());
            manager->error(LERP_BLUR_MANAGER_V1_ERROR_BLUR_EXISTS, "LerpBlur already present");
            return;
        }
        iter->second->setResource(makeShared<CLerpBlurSurfaceV1>(manager->client(), manager->version(), id));
        blur = iter->second.get();
    } else {
        blur = m_blurs.emplace(surface, makeUnique<CLerpBlurSurface>(makeShared<CLerpBlurSurfaceV1>(manager->client(), manager->version(), id), surface)).first->second.get();
    }

    if UNLIKELY (!blur->good()) {
        manager->noMemory();
        m_blurs.erase(surface);
        return;
    }
}
