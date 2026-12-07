#include "EdgeRevealGesture.hpp"

using namespace Input;

void CEdgeRevealGesture::configure(eEdgeRevealMode mode, int64_t dwellMs) {
    if (mode != m_mode)
        reset();

    m_mode    = mode;
    m_dwellMs = dwellMs;
}

void CEdgeRevealGesture::reset() {
    m_edge       = REVEAL_EDGE_NONE;
    m_edgeSince  = 0;
    m_fired      = false;
    m_lastPushMs = -1;
    m_lastBumpMs = -1;
}

eRevealEdge CEdgeRevealGesture::onSample(const SSample& sample) {
    if (m_mode == EDGE_REVEAL_OFF) {
        reset();
        return REVEAL_EDGE_NONE;
    }

    const auto NOW = sample.timeMs;

    if (sample.edge == REVEAL_EDGE_NONE) {
        // keep the last bump: leaving and coming back is how a double bump starts over
        m_edge       = REVEAL_EDGE_NONE;
        m_fired      = false;
        m_lastPushMs = -1;
        return REVEAL_EDGE_NONE;
    }

    const bool ARRIVED = sample.edge != m_edge;
    if (ARRIVED) {
        if (m_edge != REVEAL_EDGE_NONE)
            m_lastBumpMs = -1; // moved straight along to another edge

        m_edge      = sample.edge;
        m_edgeSince = NOW;
        m_fired     = false;
    }

    if (sample.buttonsHeld) {
        // dragging or panning against the edge is never a reveal, and restarts the dwell
        m_edgeSince  = NOW;
        m_lastBumpMs = -1;
        m_lastPushMs = NOW;
        return REVEAL_EDGE_NONE;
    }

    if (m_fired)
        return REVEAL_EDGE_NONE;

    if (m_mode == EDGE_REVEAL_DWELL) {
        if (NOW - m_edgeSince < m_dwellMs)
            return REVEAL_EDGE_NONE;

        m_fired = true;
        return m_edge;
    }

    // double bump
    const bool BUMP = ARRIVED || (sample.pushing && (m_lastPushMs < 0 || NOW - m_lastPushMs >= BUMP_PAUSE_MS));
    if (ARRIVED || sample.pushing)
        m_lastPushMs = NOW;

    if (!BUMP)
        return REVEAL_EDGE_NONE;

    if (m_lastBumpMs >= 0 && m_lastBumpEdge == m_edge && NOW - m_lastBumpMs <= BUMP_WINDOW_MS) {
        m_lastBumpMs = -1;
        m_fired      = true;
        return m_edge;
    }

    m_lastBumpMs   = NOW;
    m_lastBumpEdge = m_edge;
    return REVEAL_EDGE_NONE;
}

std::optional<int64_t> CEdgeRevealGesture::dwellDeadline() const {
    if (m_mode != EDGE_REVEAL_DWELL || m_edge == REVEAL_EDGE_NONE || m_fired)
        return std::nullopt;

    return m_edgeSince + m_dwellMs;
}
