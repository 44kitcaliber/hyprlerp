#include "GtkShell.hpp"
#include "core/Compositor.hpp"
#include <ranges>

static std::string orEmpty(const char* str) {
    return str ? str : "";
}

CGtkSurface::CGtkSurface(SP<CGtkSurface1> resource_, SP<CWLSurfaceResource> surface_) : m_surface(surface_), m_resource(resource_) {
    if UNLIKELY (!good())
        return;

    m_resource->setRelease([this](CGtkSurface1*) { PROTO::gtkShell->destroyResource(this); });
    m_resource->setOnDestroy([this](CGtkSurface1*) { PROTO::gtkShell->destroyResource(this); });

    m_resource->setSetDbusProperties(
        [this](CGtkSurface1*, const char* appID, const char* appMenuPath, const char* menubarPath, const char* windowPath, const char* applicationPath, const char* busName) {
            if (!busName || !*busName)
                m_menu.reset();
            else
                m_menu = Desktop::View::SWindowAppMenu{
                    .type            = Desktop::View::SWindowAppMenu::APPMENU_GMENU,
                    .service         = busName,
                    .menubarPath     = orEmpty(menubarPath),
                    .appMenuPath     = orEmpty(appMenuPath),
                    .applicationPath = orEmpty(applicationPath),
                    .windowPath      = orEmpty(windowPath),
                    .appID           = orEmpty(appID),
                };

            Desktop::View::appMenuChangedForSurface(m_surface.lock());
        });

    // not supported: focus and activation go through xdg_activation, modality through xdg_dialog
    m_resource->setSetModal([](CGtkSurface1*) { ; });
    m_resource->setUnsetModal([](CGtkSurface1*) { ; });
    m_resource->setPresent([](CGtkSurface1*, uint32_t) { ; });
    m_resource->setRequestFocus([](CGtkSurface1*, const char*) { ; });
}

bool CGtkSurface::good() {
    return m_resource->resource();
}

// advertise at most v4: from v5 on, clients hand titlebar gestures (double/middle/right click) to the compositor, which we don't implement
CGtkShellProtocol::CGtkShellProtocol(const wl_interface* iface, const int& ver, const std::string& name) : IWaylandProtocol(iface, ver, name) {
    ;
}

void CGtkShellProtocol::bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id) {
    const auto RESOURCE = m_shells.emplace_back(makeUnique<CGtkShell1>(client, ver, id)).get();
    RESOURCE->setOnDestroy([this](CGtkShell1* p) { onShellResourceDestroy(p->resource()); });

    RESOURCE->setGetGtkSurface([this](CGtkShell1* pShell, uint32_t id, wl_resource* surface) { createSurface(pShell, id, surface); });
    RESOURCE->setSetStartupId([](CGtkShell1*, const char*) { ; });
    RESOURCE->setSystemBell([](CGtkShell1*, wl_resource*) { ; });
    RESOURCE->setNotifyLaunch([](CGtkShell1*, const char*) { ; });

    // no capabilities: clients keep showing their menus in their own windows
    RESOURCE->sendCapabilities(0);
}

std::optional<Desktop::View::SWindowAppMenu> CGtkShellProtocol::menuForSurface(const SP<CWLSurfaceResource>& surface) const {
    for (const auto& gtkSurface : m_surfaces | std::views::reverse) {
        if (gtkSurface->m_surface == surface)
            return gtkSurface->m_menu;
    }

    return std::nullopt;
}

void CGtkShellProtocol::onShellResourceDestroy(wl_resource* res) {
    std::erase_if(m_shells, [&](const auto& other) { return other->resource() == res; });
}

void CGtkShellProtocol::destroyResource(CGtkSurface* surface) {
    const auto SURFACE = surface->m_surface.lock();
    std::erase_if(m_surfaces, [&](const auto& other) { return other.get() == surface; });
    Desktop::View::appMenuChangedForSurface(SURFACE);
}

void CGtkShellProtocol::createSurface(CGtkShell1* pShell, uint32_t id, wl_resource* surface) {
    const auto CLIENT = pShell->client();
    const auto RESOURCE =
        m_surfaces.emplace_back(makeUnique<CGtkSurface>(makeShared<CGtkSurface1>(CLIENT, pShell->version(), id), CWLSurfaceResource::fromResource(surface))).get();

    if UNLIKELY (!RESOURCE->good()) {
        pShell->noMemory();
        m_surfaces.pop_back();
        return;
    }
}
