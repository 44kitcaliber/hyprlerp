#pragma once

#include "EdgeRevealGesture.hpp"
#include "../desktop/DesktopTypes.hpp"
#include "../helpers/memory/Memory.hpp"
#include "../helpers/math/Math.hpp"

namespace EventLoop {
    class CEventLoopTimer;
}

namespace Input {
    // Reveals a top-layer shell surface (Dock, Menu Bar) over a true-fullscreen window when the pointer makes an
    // intentional gesture at the screen edge it sits on (see CEdgeRevealGesture). The layer is only raised for
    // pointer input: keyboard focus stays on the fullscreen window until the user clicks something that takes it.
    // Never active while a pointer constraint (lock/confine) is, so games that grab the pointer are unaffected.
    // Configured by layers:fullscreen_edge_reveal_{bottom,top,delay,namespaces}.
    class CFullscreenEdgeReveal {
      public:
        CFullscreenEdgeReveal();
        ~CFullscreenEdgeReveal();

        // after every pointer motion; delta is the relative motion in layout pixels (zero for absolute motion)
        void  onPointerMotion(const Vector2D& delta);
        void  onButton(bool pressed);

        PHLLS revealedLayer() const;

      private:
        void                evaluate(const Vector2D& delta);
        void                onTimer();
        void                armTimer(int64_t inMs);

        PHLLS               candidateAt(const PHLMONITOR& monitor, const Vector2D& pos, eRevealEdge& edge) const;
        bool                pointerKeepsReveal(const Vector2D& pos) const;
        bool                fullscreenActive(const PHLMONITOR& monitor) const;
        bool                gestureAllowed() const;
        static eEdgeRevealMode modeFor(eRevealEdge edge);

        void                reveal(const PHLLS& layer);
        void                conceal();

        CEdgeRevealGesture  m_gesture;
        PHLLSREF            m_revealed;
        PHLMONITORREF       m_revealedMonitor;
        eRevealEdge         m_revealedEdge = REVEAL_EDGE_NONE;
        int64_t             m_lastKeepMs = 0;

        SP<EventLoop::CEventLoopTimer> m_timer;
    };
}
