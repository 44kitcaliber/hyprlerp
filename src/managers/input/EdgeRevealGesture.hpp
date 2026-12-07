#pragma once

#include <cstdint>
#include <optional>

namespace Input {
    enum eEdgeRevealMode : uint8_t {
        EDGE_REVEAL_OFF         = 0,
        EDGE_REVEAL_DWELL       = 1,
        EDGE_REVEAL_DOUBLE_BUMP = 2,
    };

    enum eRevealEdge : uint8_t {
        REVEAL_EDGE_NONE = 0,
        REVEAL_EDGE_TOP,
        REVEAL_EDGE_BOTTOM,
    };

    // Recognizes an intentional "reveal" gesture at a screen edge over fullscreen, from pointer samples only.
    // Dwell: the pointer rests at the edge for the dwell time with no button held.
    // Double bump: the pointer bumps the edge twice; a bump is arriving at the edge, or pushing into it again
    // after a pause. A single arrival or a continuous push never counts twice.
    class CEdgeRevealGesture {
      public:
        struct SSample {
            eRevealEdge edge        = REVEAL_EDGE_NONE; // the edge the pointer is at, NONE when it is not at a revealable edge
            bool        pushing     = false;            // relative motion goes into that edge
            bool        buttonsHeld = false;
            int64_t     timeMs      = 0;
        };

        static constexpr int64_t BUMP_PAUSE_MS  = 120; // a push after this long without one is a new bump
        static constexpr int64_t BUMP_WINDOW_MS = 600; // the second bump must follow the first within this

        void                     configure(eEdgeRevealMode mode, int64_t dwellMs);

        // Returns the edge to reveal now, or REVEAL_EDGE_NONE. Fires at most once per stay at an edge.
        eRevealEdge              onSample(const SSample& sample);

        // When a dwell is pending, the time it completes (feed a sample then).
        std::optional<int64_t>   dwellDeadline() const;

        void                     reset();

      private:
        eEdgeRevealMode m_mode    = EDGE_REVEAL_DWELL;
        int64_t         m_dwellMs = 450;

        eRevealEdge     m_edge      = REVEAL_EDGE_NONE;
        int64_t         m_edgeSince = 0; // dwell start: arrival, or the last time a button was held
        bool            m_fired     = false;

        int64_t         m_lastPushMs = -1;
        int64_t         m_lastBumpMs = -1;
        eRevealEdge     m_lastBumpEdge = REVEAL_EDGE_NONE;
    };
}
