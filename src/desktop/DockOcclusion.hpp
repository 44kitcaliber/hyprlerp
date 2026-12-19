#pragma once

#include "../helpers/memory/Memory.hpp"
#include "../helpers/signal/Signal.hpp"
#include "DesktopTypes.hpp"

#include <string>
#include <unordered_map>

namespace Desktop {
    struct SDockRect {
        double x = 0.0;
        double w = 0.0;
        double h = 0.0;
    };

    struct SOcclusionWindow {
        bool   mapped     = false;
        bool   hidden     = false;
        bool   minimized  = false;
        bool   floating   = false;
        bool   fullscreen = false;
        double x          = 0.0;
        double y          = 0.0;
        double w          = 0.0;
        double h          = 0.0;
    };

    // Pure geometry predicate shared with unit tests.
    bool dockRectOccluded(double monX, double monY, double monW, double monH, const SDockRect& rect, const SOcclusionWindow& win);

    class CDockOcclusion {
      public:
        CDockOcclusion()  = default;
        ~CDockOcclusion() = default;

        // Registers or updates a monitor's logical rest dock rect and returns current busy state.
        bool setRect(const std::string& monName, double x, double w, double h);
        void clearRect(const std::string& monName);

        void recomputeAll();
        void recomputeMonitor(PHLMONITOR mon, PHLWINDOW exclude = nullptr);
        void recomputeForWindow(PHLWINDOW window, PHLWINDOW exclude = nullptr);

      private:
        void                                       ensureListeners();
        void                                       clearListeners();
        bool                                       computeBusy(PHLMONITOR mon, const SDockRect& rect, PHLWINDOW exclude) const;
        void                                       publishIfChanged(const std::string& monName, bool busy);

        std::unordered_map<std::string, SDockRect> m_rects;
        std::unordered_map<std::string, bool>      m_busy;
        bool                                       m_listening = false;

        struct {
            CHyprSignalListener openLate;
            CHyprSignalListener close;
            CHyprSignalListener destroy;
            CHyprSignalListener moveToWorkspace;
            CHyprSignalListener fullscreen;
            CHyprSignalListener minimize;
            CHyprSignalListener floating;
            CHyprSignalListener pin;
            CHyprSignalListener wsActive;
            CHyprSignalListener wsSpecial;
            CHyprSignalListener wsMoveToMonitor;
            CHyprSignalListener monRemoved;
            CHyprSignalListener monLayout;
            CHyprSignalListener configReloaded;
        } m_listeners;
    };

    UP<CDockOcclusion>& dockOcclusion();
    CDockOcclusion*     dockOcclusionIfActive();
}
