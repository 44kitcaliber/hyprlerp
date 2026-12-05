#pragma once

#include "AnimatedDecorationGradient.hpp"
#include "IHyprWindowDecoration.hpp"
#include "../../helpers/math/CornerRadii.hpp"

namespace Render {
    struct SShadowFalloff;
}

struct SShadowRenderData {
    bool               valid = false;
    CBox               fullBox;
    Math::SCornerRadii rounding      = 0;
    float              roundingPower = 0;
    float              range         = 0;
    float              power         = 3;
    bool               gaussian      = false;
};

class CHyprDropShadowDecoration : public IHyprWindowDecoration {
  public:
    CHyprDropShadowDecoration(PHLWINDOW);
    virtual ~CHyprDropShadowDecoration() = default;

    virtual SDecorationPositioningInfo getPositioningInfo() override;

    virtual void                       onPositioningReply(const SDecorationPositioningReply& reply) override;

    virtual void                       draw(Render::CRenderContext& ctx, PHLMONITOR, float const& a, const Render::SWindowRenderPresentation& presentation) override;

    virtual eDecorationType            getDecorationType() override;

    virtual void                       updateWindow(PHLWINDOW) override;

    virtual void                       damageEntire() override;

    virtual eDecorationLayer           getDecorationLayer() override;

    virtual uint64_t                   getDecorationFlags() override;

    virtual std::string                getDisplayName() override;

    virtual void                       initializeAnimations() override;
    virtual void                       updateState() override;
    virtual void                       onWindowMap() override;
    virtual void                       onWindowFocus() override;

    bool                               canRender(PHLMONITOR);
    std::optional<CBox>                boundingBoxLogical(PHLMONITOR pMonitor, const Render::SWindowRenderPresentation& presentation) const;
    bool              peekBackdropFingerprint(PHLMONITOR pMonitor, float a, const Render::SWindowRenderPresentation& presentation, CBox& outPhysBox, uint64_t& outHash) const;
    SShadowRenderData getRenderData(Render::CRenderContext& ctx, PHLMONITOR, float const& a, const Render::SWindowRenderPresentation& presentation);
    void              reposition(Render::CRenderContext& ctx);

    // TODO remove
    void render(Render::CRenderContext& ctx, PHLMONITOR, float const& a, const Render::SWindowRenderPresentation& presentation);

  private:
    struct SShadowShape {
        float    range = 0;
        float    power = 3;
        Vector2D offset;
    };

    SBoxExtents                 m_extents;
    SBoxExtents                 m_reportedExtents;

    PHLWINDOWREF                m_window;

    CAnimatedDecorationGradient m_gradient;
    PHLANIMVAR<float>           m_activeProgress;

    static SShadowShape         stateShape(bool active);
    SShadowShape                currentShape() const;
    static CBox                 shadowBox(const CBox& windowBox, const SShadowShape& shape);

    Vector2D                    m_lastWindowPos;
    Vector2D                    m_lastWindowSize;

    void drawShadowInternal(Render::CRenderContext& ctx, const CBox& box, Math::SCornerRadii round, float roundingPower, const Render::SShadowFalloff& falloff,
                            const Config::CGradientValueData& grad, float a, const Render::SWindowRenderPresentation& presentation);
    void drawShadowInternal(Render::CRenderContext& ctx, const CBox& box, Math::SCornerRadii round, float roundingPower, const Render::SShadowFalloff& falloff,
                            const Config::CGradientValueData& grad1, const Config::CGradientValueData& grad2, float lerp, float a,
                            const Render::SWindowRenderPresentation& presentation);

    CBox m_lastWindowBox          = {0};
    CBox m_lastWindowBoxWithDecos = {0};
};
