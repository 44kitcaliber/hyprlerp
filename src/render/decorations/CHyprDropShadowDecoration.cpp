#include "CHyprDropShadowDecoration.hpp"
#include "../../desktop/view/window/WindowPresentation.hpp"

#include <algorithm>
#include "../BackdropHash.hpp"
#include "../../Compositor.hpp"
#include "../../animation/AnimationManager.hpp"
#include "../../config/shared/animation/AnimationTree.hpp"
#include "../../config/ConfigValue.hpp"
#include "../../desktop/state/FocusState.hpp"
#include "../pass/ShadowPassElement.hpp"
#include "../Renderer.hpp"
#include "../WindowRenderPresentation.hpp"
#include "../pass/RectPassElement.hpp"
#include "../pass/TextureMatteElement.hpp"
#include "../../state/MonitorState.hpp"

CHyprDropShadowDecoration::CHyprDropShadowDecoration(PHLWINDOW pWindow) : IHyprWindowDecoration(pWindow), m_window(pWindow) {
    ;
}

eDecorationType CHyprDropShadowDecoration::getDecorationType() {
    return DECORATION_SHADOW;
}

SDecorationPositioningInfo CHyprDropShadowDecoration::getPositioningInfo() {
    SDecorationPositioningInfo info;
    info.policy         = DECORATION_POSITION_ABSOLUTE;
    info.desiredExtents = m_extents;
    info.edges          = DECORATION_EDGE_BOTTOM | DECORATION_EDGE_LEFT | DECORATION_EDGE_RIGHT | DECORATION_EDGE_TOP;

    m_reportedExtents = m_extents;
    return info;
}

void CHyprDropShadowDecoration::onPositioningReply(const SDecorationPositioningReply& reply) {
    updateWindow(m_window.lock());
}

uint64_t CHyprDropShadowDecoration::getDecorationFlags() {
    return DECORATION_NON_SOLID;
}

std::string CHyprDropShadowDecoration::getDisplayName() {
    return "Drop Shadow";
}

void CHyprDropShadowDecoration::initializeAnimations() {
    m_gradient.initializeAnimations(m_window.lock(), self(), "fadeShadow", "shadowangle");
    Animation::mgr()->createAnimation(1.F, m_activeProgress, Config::animationTree()->getAnimationPropertyConfig("fadeShadow"), m_window.lock(), self(), AVARDAMAGE_DECORATION);
}

CHyprDropShadowDecoration::SShadowShape CHyprDropShadowDecoration::stateShape(bool active) {
    static auto PRANGE          = CConfigValue<Config::INTEGER>("decoration:shadow:range");
    static auto PRANGEINACTIVE  = CConfigValue<Config::INTEGER>("decoration:shadow:range_inactive");
    static auto PPOWER          = CConfigValue<Config::INTEGER>("decoration:shadow:render_power");
    static auto PPOWERINACTIVE  = CConfigValue<Config::INTEGER>("decoration:shadow:render_power_inactive");
    static auto POFFSET         = CConfigValue<Config::VEC2>("decoration:shadow:offset");
    static auto POFFSETINACTIVE = CConfigValue<Config::VEC2>("decoration:shadow:offset_inactive");

    const auto  pick = [active](const auto& value, const auto& inactive) { return !active && inactive.setByUser() ? *inactive : *value; };
    const auto  OFFSET = pick(POFFSET, POFFSETINACTIVE);

    return {
        .range  = sc<float>(pick(PRANGE, PRANGEINACTIVE)),
        .power  = sc<float>(pick(PPOWER, PPOWERINACTIVE)),
        .offset = {OFFSET.x, OFFSET.y},
    };
}

CHyprDropShadowDecoration::SShadowShape CHyprDropShadowDecoration::currentShape() const {
    const auto  ACTIVE   = stateShape(true);
    const auto  INACTIVE = stateShape(false);
    const float T        = m_activeProgress ? m_activeProgress->value() : 1.F;

    return {
        .range  = INACTIVE.range + ((ACTIVE.range - INACTIVE.range) * T),
        .power  = INACTIVE.power + ((ACTIVE.power - INACTIVE.power) * T),
        .offset = INACTIVE.offset + ((ACTIVE.offset - INACTIVE.offset) * T),
    };
}

CBox CHyprDropShadowDecoration::shadowBox(const CBox& windowBox, const SShadowShape& shape) {
    static auto PSHADOWSCALE = CConfigValue<Config::FLOAT>("decoration:shadow:scale");

    CBox        box = windowBox;
    box.x -= shape.range;
    box.y -= shape.range;
    box.w += 2 * shape.range;
    box.h += 2 * shape.range;

    // scale the box in relation to the center of the box
    return box.scaleFromCenter(std::clamp(*PSHADOWSCALE, 0.f, 1.f)).translate(shape.offset);
}

void CHyprDropShadowDecoration::updateState() {
    static auto PSHADOWCOL         = CConfigValue<Config::IComplexConfigValue>("decoration:shadow:color");
    static auto PSHADOWCOLINACTIVE = CConfigValue<Config::IComplexConfigValue>("decoration:shadow:color_inactive");

    const auto  PWINDOW = m_window.lock();
    if (!PWINDOW)
        return;

    const bool ACTIVE = PWINDOW == Desktop::focusState()->window();
    if (m_activeProgress && m_activeProgress->goal() != (ACTIVE ? 1.F : 0.F))
        *m_activeProgress = ACTIVE ? 1.F : 0.F;

    const auto TRAITS = PWINDOW->backend().traits();
    if (TRAITS.overrideRedirect || TRAITS.suggestsNoBorder) {
        m_gradient.setTarget(Config::CGradientValueData{CHyprColor(0, 0, 0, 0)}, false);
        return;
    }

    auto* const SHADOWCOL         = sc<Config::CGradientValueData*>(PSHADOWCOL.ptr());
    auto* const SHADOWCOLINACTIVE = sc<Config::CGradientValueData*>(PSHADOWCOLINACTIVE.ptr());
    if (ACTIVE) {
        m_gradient.setTarget(*SHADOWCOL);
        return;
    }

    m_gradient.setTarget(PSHADOWCOLINACTIVE.setByUser() ? *SHADOWCOLINACTIVE : *SHADOWCOL);
}

void CHyprDropShadowDecoration::onWindowMap() {
    m_gradient.onWindowMap();
    // A window maps at its focus state's size instead of growing into it.
    if (m_activeProgress)
        m_activeProgress->setValueAndWarp(m_activeProgress->goal());
}

void CHyprDropShadowDecoration::onWindowFocus() {
    m_gradient.onWindowFocus();
}

void CHyprDropShadowDecoration::damageEntire() {
    static auto PSHADOWS = CConfigValue<Config::BOOL>("decoration:shadow:enabled");

    if (!(*PSHADOWS))
        return; // disabled

    const auto PWINDOW = m_window.lock();
    const auto pos     = PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    const auto size    = PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);

    CBox       shadowBox = {pos.x - m_extents.topLeft.x, pos.y - m_extents.topLeft.y, size.x + m_extents.topLeft.x + m_extents.bottomRight.x,
                            size.y + m_extents.topLeft.y + m_extents.bottomRight.y};

    const auto PWORKSPACE  = PWINDOW->presentation().workspace();
    const auto applyOffset = [&](CBox& b) {
        if (PWORKSPACE && PWORKSPACE->m_renderOffset->isBeingAnimated() && !(PWINDOW->m_state & Desktop::View::WINDOW_STATE_PINNED))
            b.translate(PWORKSPACE->m_renderOffset->value());
        b.translate(PWINDOW->presentation().floatingOffset());
    };

    applyOffset(shadowBox);

    CRegion shadowRegion(shadowBox);

    for (auto const& m : State::monitorState()->monitors()) {
        if (!Render::renderer()->shouldRenderWindow(PWINDOW, m)) {
            const CRegion monitorRegion({m->m_position, m->m_size});
            shadowRegion.subtract(monitorRegion);
        }
    }

    Render::renderer()->damageRegion(shadowRegion);
}

void CHyprDropShadowDecoration::updateWindow(PHLWINDOW pWindow) {
    const auto PWINDOW = m_window.lock();

    m_lastWindowPos  = PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    m_lastWindowSize = PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT);

    m_lastWindowBox          = {m_lastWindowPos.x, m_lastWindowPos.y, m_lastWindowSize.x, m_lastWindowSize.y};
    m_lastWindowBoxWithDecos = Render::decorationPositioner()->getBoxWithIncludedDecos(pWindow);
}

void CHyprDropShadowDecoration::draw(Render::CRenderContext& ctx, PHLMONITOR pMonitor, float const& a, const Render::SWindowRenderPresentation& presentation) {
    static auto PSHADOWS = CConfigValue<Config::BOOL>("decoration:shadow:enabled");
    if (!*PSHADOWS)
        return;

    const auto SELF = dynamicPointerCast<CHyprDropShadowDecoration>(self());
    if (!SELF)
        return;

    CShadowPassElement::SShadowData data;
    data.deco         = SELF;
    data.a            = a;
    data.presentation = presentation;
    Render::IHyprRenderer::addPassElement(ctx, makeUnique<CShadowPassElement>(data));
}

bool CHyprDropShadowDecoration::canRender(PHLMONITOR pMonitor) {
    static auto PSHADOWS = CConfigValue<Config::BOOL>("decoration:shadow:enabled");
    if (!(*PSHADOWS))
        return false; // disabled

    const auto PWINDOW = m_window.lock();

    if (!validMapped(PWINDOW))
        return false;

    {
        static constexpr auto HAS_ALPHA = [](const auto& c) { return c.a > 0.001f; };
        const auto            GRADIENT  = m_gradient.renderState();
        if (std::none_of(GRADIENT.current.m_colors.begin(), GRADIENT.current.m_colors.end(), HAS_ALPHA)) {
            if (!GRADIENT.transitioning)
                return false;
            if (std::none_of(GRADIENT.previous.m_colors.begin(), GRADIENT.previous.m_colors.end(), HAS_ALPHA))
                return false;
        }
    }

    if (!PWINDOW->m_ruleApplicator->decorate().valueOrDefault())
        return false;

    if (PWINDOW->m_ruleApplicator->noShadow().valueOrDefault() || (PWINDOW->isSelfFramedCSD() && !PWINDOW->m_ruleApplicator->noShadow().hasValue()))
        return false;

    return true;
}

std::optional<CBox> CHyprDropShadowDecoration::boundingBoxLogical(PHLMONITOR pMonitor, const Render::SWindowRenderPresentation& presentation) const {
    static auto PSHADOWS = CConfigValue<Config::BOOL>("decoration:shadow:enabled");

    if (!*PSHADOWS || !pMonitor)
        return CBox{};

    const auto PWINDOW = m_window.lock();
    if (!validMapped(PWINDOW) || !PWINDOW->m_ruleApplicator->decorate().valueOrDefault() || PWINDOW->m_ruleApplicator->noShadow().valueOrDefault() ||
        (PWINDOW->isSelfFramedCSD() && !PWINDOW->m_ruleApplicator->noShadow().hasValue()))
        return CBox{};

    CBox fullBox = shadowBox(Render::decorationPositioner()->getBoxWithIncludedDecos(PWINDOW).translate(-pMonitor->m_position + presentation.workspaceOffset), currentShape());
    fullBox.translate(presentation.floatingOffset);

    if (fullBox.width < 1 || fullBox.height < 1)
        return CBox{};

    return fullBox.expand(2.0).round();
}

bool CHyprDropShadowDecoration::peekBackdropFingerprint(PHLMONITOR pMonitor, float a, const Render::SWindowRenderPresentation& presentation, CBox& outPhysBox,
                                                        uint64_t& outHash) const {
    static auto PSHADOWS        = CConfigValue<Config::BOOL>("decoration:shadow:enabled");
    static auto PSHADOWSHARP    = CConfigValue<Config::BOOL>("decoration:shadow:sharp");
    static auto PSHADOWGAUSSIAN = CConfigValue<Config::BOOL>("decoration:shadow:gaussian");

    if (!*PSHADOWS || !pMonitor)
        return false;

    const auto PWINDOW = m_window.lock();
    if (!validMapped(PWINDOW) || !PWINDOW->m_ruleApplicator->decorate().valueOrDefault() || PWINDOW->m_ruleApplicator->noShadow().valueOrDefault() ||
        (PWINDOW->isSelfFramedCSD() && !PWINDOW->m_ruleApplicator->noShadow().hasValue()))
        return false;

    const auto GRADIENT  = m_gradient.renderState();
    auto       hasAlpha  = [](const auto& c) { return c.a > 0.001f; };
    const bool anyActive = std::any_of(GRADIENT.current.m_colors.begin(), GRADIENT.current.m_colors.end(), hasAlpha) ||
        (GRADIENT.transitioning && std::any_of(GRADIENT.previous.m_colors.begin(), GRADIENT.previous.m_colors.end(), hasAlpha));
    if (!anyActive)
        return false;

    const auto BORDERSIZE       = PWINDOW->presentation().borderSize();
    const auto ROUNDINGBASE     = PWINDOW->presentation().rounding();
    const auto ROUNDINGPOWER    = PWINDOW->presentation().roundingPower();
    const auto CORRECTIONOFFSET = sc<float>(BORDERSIZE * (M_SQRT2 - 1) * std::max(2.0 - ROUNDINGPOWER, 0.0));
    const auto ROUNDING         = ROUNDINGBASE.expanded(BORDERSIZE - CORRECTIONOFFSET);

    const auto SHAPE   = currentShape();
    CBox       fullBox = shadowBox(Render::decorationPositioner()->getBoxWithIncludedDecos(PWINDOW).translate(-pMonitor->m_position + presentation.workspaceOffset), SHAPE);
    fullBox.translate(presentation.floatingOffset);

    if (fullBox.width < 1 || fullBox.height < 1)
        return false;

    fullBox.scale(pMonitor->m_scale).round();
    outPhysBox = fullBox;

    namespace BH = Render::BackdropHash;
    uint64_t h   = 0x534841444f57ULL;
    BH::mixBox(h, fullBox);
    BH::mixRadii(h, ROUNDING);
    BH::mixFloat(h, ROUNDINGPOWER);
    BH::mixFloat(h, SHAPE.range);
    BH::mixFloat(h, SHAPE.power);
    BH::mix(h, sc<uint64_t>(*PSHADOWSHARP));
    BH::mix(h, sc<uint64_t>(*PSHADOWGAUSSIAN));
    BH::mixFloat(h, a);
    BH::mixAnimatedGradient(h, GRADIENT);
    outHash = h;
    return true;
}

SShadowRenderData CHyprDropShadowDecoration::getRenderData(Render::CRenderContext& ctx, PHLMONITOR pMonitor, float const& a,
                                                           const Render::SWindowRenderPresentation& presentation) {
    if (!canRender(pMonitor))
        return {};

    const auto  PWINDOW = m_window.lock();

    static auto PSHADOWSCALE    = CConfigValue<Config::FLOAT>("decoration:shadow:scale");
    static auto PSHADOWGAUSSIAN = CConfigValue<Config::BOOL>("decoration:shadow:gaussian");

    const auto  BORDERSIZE       = PWINDOW->presentation().borderSize();
    const auto  ROUNDINGBASE     = Math::SCornerRadii{PWINDOW->presentation().rounding()};
    const auto  ROUNDINGPOWER    = PWINDOW->presentation().roundingPower();
    const auto  CORRECTIONOFFSET = (BORDERSIZE * (M_SQRT2 - 1) * std::max(2.0 - ROUNDINGPOWER, 0.0));
    const auto  ROUNDING         = ROUNDINGBASE.expanded(BORDERSIZE - CORRECTIONOFFSET);
    const auto  WORKSPACEOFFSET  = presentation.workspaceOffset;

    updateWindow(PWINDOW);

    // draw the shadow
    const auto WINDOWBOX = m_lastWindowBoxWithDecos.copy().translate(-pMonitor->m_position + WORKSPACEOFFSET);
    const auto SHAPE     = currentShape();
    CBox       fullBox   = shadowBox(WINDOWBOX, SHAPE);

    // Cover both focus states so a focus fade never re-lays out the window.
    const auto ACTIVEBOX   = shadowBox(WINDOWBOX, stateShape(true));
    const auto INACTIVEBOX = shadowBox(WINDOWBOX, stateShape(false));
    const auto EXTENTTL    = Vector2D{std::min(ACTIVEBOX.x, INACTIVEBOX.x), std::min(ACTIVEBOX.y, INACTIVEBOX.y)};
    const auto EXTENTBR    = Vector2D{std::max(ACTIVEBOX.x + ACTIVEBOX.w, INACTIVEBOX.x + INACTIVEBOX.w), std::max(ACTIVEBOX.y + ACTIVEBOX.h, INACTIVEBOX.y + INACTIVEBOX.h)};

    // Build the rendered box in device pixels from the window box, so it lines up with the surface and border.
    const float SHADOWSCALE  = std::clamp(*PSHADOWSCALE, 0.f, 1.f);
    const auto  WINDOWORIGIN = m_lastWindowPos + WORKSPACEOFFSET + presentation.floatingOffset - pMonitor->m_position;
    const auto  DECOEXTENTS  = m_lastWindowBoxWithDecos.extentsFrom(m_lastWindowBox);
    CBox        renderBox    = CBox{WINDOWORIGIN, m_lastWindowSize}.scale(pMonitor->m_scale).round();
    renderBox.addExtents((DECOEXTENTS * pMonitor->m_scale).round());
    renderBox.expand(std::round(SHAPE.range * pMonitor->m_scale));
    renderBox.scaleFromCenter(SHADOWSCALE).translate(SHAPE.offset * pMonitor->m_scale).round();

    m_lastWindowPos += WORKSPACEOFFSET;
    m_extents = {
        .topLeft =
            {
                m_lastWindowPos.x - EXTENTTL.x - pMonitor->m_position.x + 2,
                m_lastWindowPos.y - EXTENTTL.y - pMonitor->m_position.y + 2,
            },
        .bottomRight =
            {
                EXTENTBR.x + pMonitor->m_position.x - m_lastWindowPos.x - m_lastWindowSize.x + 2,
                EXTENTBR.y + pMonitor->m_position.y - m_lastWindowPos.y - m_lastWindowSize.y + 2,
            },
    };

    if (fullBox.width < 1 || fullBox.height < 1)
        return {}; // don't draw invisible shadows

    ctx.m_data.currentWindow = m_window;

    return {
        .valid         = true,
        .fullBox       = renderBox,
        .rounding      = ROUNDING,
        .roundingPower = ROUNDINGPOWER,
        .range         = SHAPE.range,
        .power         = SHAPE.power,
        .gaussian      = *PSHADOWGAUSSIAN,
    };
}

void CHyprDropShadowDecoration::reposition(Render::CRenderContext& ctx) {
    if (m_extents != m_reportedExtents)
        Render::decorationPositioner()->repositionDeco(this);

    ctx.m_data.currentWindow.reset();
}

// TODO remove
void CHyprDropShadowDecoration::render(Render::CRenderContext& ctx, PHLMONITOR pMonitor, float const& a, const Render::SWindowRenderPresentation& presentation) {
    auto data = getRenderData(ctx, pMonitor, a, presentation);
    if (!data.valid)
        return;

    const auto PWINDOW = m_window.lock();

    Render::renderer()->disableScissor();

    const auto                   GRADIENT = m_gradient.renderState();
    const Render::SShadowFalloff FALLOFF  = {.range = sc<float>(data.range * pMonitor->m_scale), .power = data.power, .gaussian = data.gaussian};

    if (GRADIENT.transitioning)
        drawShadowInternal(ctx, data.fullBox, data.rounding * pMonitor->m_scale, data.roundingPower, FALLOFF, GRADIENT.previous, GRADIENT.current, GRADIENT.progress, a,
                           presentation);
    else
        drawShadowInternal(ctx, data.fullBox, data.rounding * pMonitor->m_scale, data.roundingPower, FALLOFF, GRADIENT.current, a, presentation);

    reposition(ctx);
}

eDecorationLayer CHyprDropShadowDecoration::getDecorationLayer() {
    return DECORATION_LAYER_BOTTOM;
}

void CHyprDropShadowDecoration::drawShadowInternal(Render::CRenderContext& ctx, const CBox& box, Math::SCornerRadii round, float roundingPower,
                                                   const Render::SShadowFalloff& falloff, const Config::CGradientValueData& grad, float a,
                                                   const Render::SWindowRenderPresentation& presentation) {
    static auto PSHADOWSHARP = CConfigValue<Config::BOOL>("decoration:shadow:sharp");

    if (box.w < 1 || box.h < 1)
        return;

    Render::renderer()->blend(true);

    if (*PSHADOWSHARP) {
        CHyprColor flatColor = grad.m_colors.empty() ? CHyprColor(0, 0, 0, 0) : grad.m_colors[0];
        flatColor.a *= a;
        Render::renderer()->draw(ctx,
                                 CRectPassElement::SRectData{
                                     .box           = box,
                                     .color         = flatColor,
                                     .round         = round,
                                     .roundingPower = roundingPower,
                                 },
                                 box);
    } else
        Render::renderer()->drawShadow(ctx, box, round, roundingPower, falloff, grad, a, presentation);
}

void CHyprDropShadowDecoration::drawShadowInternal(Render::CRenderContext& ctx, const CBox& box, Math::SCornerRadii round, float roundingPower,
                                                   const Render::SShadowFalloff& falloff, const Config::CGradientValueData& grad1, const Config::CGradientValueData& grad2,
                                                   float lerp, float a, const Render::SWindowRenderPresentation& presentation) {
    static auto PSHADOWSHARP = CConfigValue<Config::BOOL>("decoration:shadow:sharp");

    if (box.w < 1 || box.h < 1)
        return;

    Render::renderer()->blend(true);

    if (*PSHADOWSHARP) {
        CHyprColor col1 = grad1.m_colors.empty() ? CHyprColor(0, 0, 0, 0) : grad1.m_colors[0];
        CHyprColor col2 = grad2.m_colors.empty() ? col1 : grad2.m_colors[0];
        CHyprColor flatColor =
            CHyprColor(col1.r + (col2.r - col1.r) * lerp, col1.g + (col2.g - col1.g) * lerp, col1.b + (col2.b - col1.b) * lerp, col1.a + (col2.a - col1.a) * lerp);
        flatColor.a *= a;
        Render::renderer()->draw(ctx,
                                 CRectPassElement::SRectData{
                                     .box           = box,
                                     .color         = flatColor,
                                     .round         = round,
                                     .roundingPower = roundingPower,
                                 },
                                 box);
    } else
        Render::renderer()->drawShadow(ctx, box, round, roundingPower, falloff, grad1, grad2, lerp, a, presentation);
}
