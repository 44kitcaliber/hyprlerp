#include "ShadowPassElement.hpp"
#include "../Context.hpp"
#include "../decorations/CHyprDropShadowDecoration.hpp"
#include "../../output/Monitor.hpp"

CShadowPassElement::CShadowPassElement(const CShadowPassElement::SShadowData& data_) : m_data(data_) {
    ;
}

bool CShadowPassElement::needsLiveBlur(Render::CRenderContext& ctx) {
    return false;
}

bool CShadowPassElement::needsPrecomputeBlur(Render::CRenderContext& ctx) {
    return false;
}

std::optional<CBox> CShadowPassElement::boundingBox(Render::CRenderContext& ctx) {
    if (!ctx.m_data.pMonitor || (ctx.m_data.renderModif.enabled && !ctx.m_data.renderModif.modifs.empty()))
        return std::nullopt;

    const auto deco = m_data.deco.lock();
    if (!deco)
        return CBox{};

    return deco->boundingBoxLogical(ctx.m_data.pMonitor.lock(), m_data.presentation);
}
