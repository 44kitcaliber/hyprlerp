#pragma once

#include <optional>
#include <string>
#include <vector>
#include "WaylandProtocol.hpp"
#include "gtk-shell.hpp"
#include "../desktop/view/window/WindowAppMenu.hpp"

class CWLSurfaceResource;

// gtk_surface1: only set_dbus_properties (the GMenuModel location) is acted on, the rest are no-ops
class CGtkSurface {
  public:
    CGtkSurface(SP<CGtkSurface1> resource, SP<CWLSurfaceResource> surface);

    bool                                         good();

    WP<CWLSurfaceResource>                       m_surface;
    std::optional<Desktop::View::SWindowAppMenu> m_menu;

  private:
    SP<CGtkSurface1> m_resource;
};

class CGtkShellProtocol : public IWaylandProtocol {
  public:
    CGtkShellProtocol(const wl_interface* iface, const int& ver, const std::string& name);

    virtual void                                 bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id);

    std::optional<Desktop::View::SWindowAppMenu> menuForSurface(const SP<CWLSurfaceResource>& surface) const;

  private:
    void                         onShellResourceDestroy(wl_resource* res);
    void                         destroyResource(CGtkSurface* surface);
    void                         createSurface(CGtkShell1* pShell, uint32_t id, wl_resource* surface);

    std::vector<UP<CGtkShell1>>  m_shells;
    std::vector<UP<CGtkSurface>> m_surfaces;

    friend class CGtkSurface;
};

namespace PROTO {
    inline UP<CGtkShellProtocol> gtkShell;
};
