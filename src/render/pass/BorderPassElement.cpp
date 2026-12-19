#include "BorderPassElement.hpp"
#include "../Context.hpp"
#include "../../output/Monitor.hpp"
#include <cmath>

CBorderPassElement::CBorderPassElement(const CBorderPassElement::SBorderData& data_) : m_data(data_) {
    ;
}

bool CBorderPassElement::needsLiveBlur(Render::CRenderContext& ctx) {
    return false;
}

bool CBorderPassElement::needsPrecomputeBlur(Render::CRenderContext& ctx) {
    return false;
}

std::optional<CBox> CBorderPassElement::boundingBox(Render::CRenderContext& ctx) {
    if (!ctx.m_data.pMonitor || m_data.box.empty() || ctx.m_data.pMonitor->m_scale <= 0.F || (ctx.m_data.renderModif.enabled && !ctx.m_data.renderModif.modifs.empty()))
        return std::nullopt;

    const double pad = std::ceil(sc<double>(m_data.borderSize) * ctx.m_data.pMonitor->m_scale) + 2.0;
    return m_data.box.copy().expand(pad).scale(1.F / ctx.m_data.pMonitor->m_scale).round();
}
