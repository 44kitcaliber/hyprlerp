#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "../../../helpers/memory/Memory.hpp"

class CWLSurfaceResource;

namespace Desktop::View {

    // where a window's menu bar lives on the session bus, as announced by the client
    struct SWindowAppMenu {
        enum eType : uint8_t {
            APPMENU_DBUSMENU = 0, // com.canonical.dbusmenu, via org_kde_kwin_appmenu
            APPMENU_GMENU,        // org.gtk.Menus / org.gtk.Actions, via gtk_surface1.set_dbus_properties
        };

        eType       type = APPMENU_DBUSMENU;
        std::string service;

        // dbusmenu
        std::string path;

        // gmenu, empty when the client did not set them
        std::string menubarPath;
        std::string appMenuPath;
        std::string applicationPath;
        std::string windowPath;
        std::string appID;

        bool        operator==(const SWindowAppMenu&) const = default;
    };

    // the menu announced for a toplevel wl_surface, if any. dbusmenu (KDE appmenu) wins over gmenu (gtk-shell).
    std::optional<SWindowAppMenu> appMenuForSurface(SP<CWLSurfaceResource> surface);

    // called by the protocols when a surface's menu address changes
    void appMenuChangedForSurface(SP<CWLSurfaceResource> surface);
}
