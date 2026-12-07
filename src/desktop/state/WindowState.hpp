#pragma once

#include "../../helpers/memory/Memory.hpp"
#include "../../helpers/signal/Signal.hpp"
#include "../DesktopTypes.hpp"
#include "WindowQuery.hpp"

#include <vector>
#include "../../helpers/memory/ManagerRegistry.hpp"

namespace Event {
    class CEventBus;
}

namespace Desktop {
    class CWindowState : public Core::Manager<Event::CEventBus> {
      public:
        CWindowState();
        ~CWindowState() = default;

        const std::vector<PHLWINDOW>& windows() const;

        CWindowQuery                  query() const;
        bool                          groupsLocked() const;
        void                          setGroupsLocked(bool locked);
        void                          raise(PHLWINDOW w);
        void                          lower(PHLWINDOW w);
        // Drop floating windows that were promoted above a true-fullscreen window back below it.
        // Skips pinned windows, members of the fullscreen window's group and windows owned by it
        // (transient chain or same client PID). Returns how many windows were demoted.
        size_t                        reclaimFullscreen(PHLWINDOW fsWindow);
        void                          clear();

        static bool                   tiledAboveFloating(const std::vector<PHLWINDOW>& windows, const PHLWORKSPACE& ws);

        // kept for compat with old code, should be removed ASAP
        // once we remove the god-awful fadeout logic
        void removeSafe(PHLWINDOW w);

      private:
        std::vector<PHLWINDOW> m_windows;
        bool                   m_groupsLocked = false;

        void                   moveToTop(PHLWINDOW w);
        void                   moveToBottom(PHLWINDOW w);
        void                   moveToZ(PHLWINDOW w, bool top);

        struct {
            CHyprSignalListener viewCreate;
        } m_listeners;
    };

    UP<CWindowState>& windowState();
};
