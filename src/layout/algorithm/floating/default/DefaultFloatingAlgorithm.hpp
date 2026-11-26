#pragma once

#include "../../FloatingAlgorithm.hpp"
#include "../../../../helpers/signal/Signal.hpp"

#include <map>
#include <optional>

namespace Layout {
    class CAlgorithm;
}

namespace Layout::Floating {
    class CDefaultFloatingAlgorithm : public IFloatingAlgorithm {
      public:
        CDefaultFloatingAlgorithm();
        virtual ~CDefaultFloatingAlgorithm();

        virtual void newTarget(SP<ITarget> target);
        virtual void movedTarget(SP<ITarget> target, std::optional<Vector2D> focalPoint = std::nullopt);
        virtual void removeTarget(SP<ITarget> target);

        virtual void resizeTarget(const Vector2D& Δ, SP<ITarget> target, eRectCorner corner = CORNER_NONE);
        virtual void moveTarget(const Vector2D& Δ, SP<ITarget> target);

        virtual void setTargetGeom(const CBox& geom, SP<ITarget> target);

        virtual void swapTargets(SP<ITarget> a, SP<ITarget> b);
        virtual void moveTargetInDirection(SP<ITarget> t, Math::eDirection dir, bool silent);

        virtual void recenter(SP<ITarget> t);
        virtual void recalculate(eRecalculateReason reason = RECALCULATE_REASON_UNKNOWN);

      private:
        CBox                fitBoxInWorkArea(const CBox& box, SP<ITarget> t, bool fully = true);
        std::optional<CBox> placeNewTarget(SP<ITarget> target, const std::optional<Vector2D>& desiredSize, bool hasClientPos, bool posOverridden);
        void                recordTargetSize(const PHLWINDOW& window);
        void                flushSpaceTargets();
        void                initAreaIfUnset();

        void                updateTarget(SP<ITarget>);

        CBox                setPositionGlobal(SP<ITarget> t, const CBox& box);

        struct SWindowData {
            CBox lastBox;
        };

        std::map<WP<ITarget>, SWindowData> m_datas;
        bool                               m_haveArea = false;
        CBox                               m_area;
        CHyprSignalListener                m_windowCloseListener;
        CHyprSignalListener                m_exitListener;
    };
};