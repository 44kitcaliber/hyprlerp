#include "InnerGlowPassElement.hpp"
#include "../Context.hpp"
#include "../decorations/CHyprInnerGlowDecoration.hpp"
#include "../../output/Monitor.hpp"

CInnerGlowPassElement::CInnerGlowPassElement(const CInnerGlowPassElement::SInnerGlowData& data_) : m_data(data_) {
    ;
}

bool CInnerGlowPassElement::needsLiveBlur(Render::CRenderContext& ctx) {
    return false;
}

bool CInnerGlowPassElement::needsPrecomputeBlur(Render::CRenderContext& ctx) {
    return false;
}

std::optional<CBox> CInnerGlowPassElement::boundingBox(Render::CRenderContext& ctx) {
    if (!ctx.m_data.pMonitor || (ctx.m_data.renderModif.enabled && !ctx.m_data.renderModif.modifs.empty()))
        return std::nullopt;

    const auto deco = m_data.deco.lock();
    if (!deco)
        return CBox{};

    return deco->boundingBoxLogical(ctx.m_data.pMonitor.lock(), m_data.presentation);
}
