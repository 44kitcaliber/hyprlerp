#pragma once

#include "Fadeout.hpp"

namespace Desktop {
    class CLayerFadeout final : public IFadeout {
      public:
        static SP<CLayerFadeout>      create(PHLLS layer, SP<Render::IFramebuffer> snapshot, float sourceAlpha);

        virtual PHLMONITORREF         monitor() const override;
        virtual eFadeoutPlane         plane() const override;
        virtual int                   zIndex() const override;
        virtual CBox                  renderBox() const override;
        virtual float                 alpha() const override;
        virtual bool                  done() const override;
        virtual SFadeoutRenderEffects effects() const override;

      private:
        CLayerFadeout() = default;

        PHLMONITORREF       m_monitor;
        eFadeoutPlane       m_plane  = FADEOUT_PLANE_LAYER_TOP;
        int                 m_zIndex = 0;
        CBox                m_geometry;
        CBox                m_clipLocal; // logical bounds relative to m_geometry
        std::optional<CBox> m_lastDamageBox;
        PHLANIMVAR<float>   m_alpha;
        bool                m_marksBlurDirty = false;
        CBox                currentVisibleBox() const;
        void                damageFadeoutBox();
    };
}
