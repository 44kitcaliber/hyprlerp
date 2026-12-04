#pragma once

#include <optional>
#include <string>
#include <vector>
#include "WaylandProtocol.hpp"
#include "appmenu.hpp"
#include "../desktop/view/window/WindowAppMenu.hpp"

class CWLSurfaceResource;

// org_kde_kwin_appmenu: a toplevel's com.canonical.dbusmenu service and object path
class CAppMenuKDE {
  public:
    CAppMenuKDE(SP<COrgKdeKwinAppmenu> resource, SP<CWLSurfaceResource> surface);

    bool                   good();

    WP<CWLSurfaceResource> m_surface;
    std::string            m_service;
    std::string            m_path;

  private:
    SP<COrgKdeKwinAppmenu> m_resource;
};

class CAppMenuKDEProtocol : public IWaylandProtocol {
  public:
    CAppMenuKDEProtocol(const wl_interface* iface, const int& ver, const std::string& name);

    virtual void                                 bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id);

    std::optional<Desktop::View::SWindowAppMenu> menuForSurface(const SP<CWLSurfaceResource>& surface) const;

  private:
    void                                       onManagerResourceDestroy(wl_resource* res);
    void                                       destroyResource(CAppMenuKDE* menu);
    void                                       createAppMenu(COrgKdeKwinAppmenuManager* pMgr, uint32_t id, wl_resource* surface);

    std::vector<UP<COrgKdeKwinAppmenuManager>> m_managers;
    std::vector<UP<CAppMenuKDE>>               m_menus;

    friend class CAppMenuKDE;
};

namespace PROTO {
    inline UP<CAppMenuKDEProtocol> appMenuKDE;
};
