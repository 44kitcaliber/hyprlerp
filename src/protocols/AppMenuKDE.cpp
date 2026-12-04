#include "AppMenuKDE.hpp"
#include "core/Compositor.hpp"
#include <ranges>

CAppMenuKDE::CAppMenuKDE(SP<COrgKdeKwinAppmenu> resource_, SP<CWLSurfaceResource> surface_) : m_surface(surface_), m_resource(resource_) {
    if UNLIKELY (!good())
        return;

    m_resource->setRelease([this](COrgKdeKwinAppmenu*) { PROTO::appMenuKDE->destroyResource(this); });
    m_resource->setOnDestroy([this](COrgKdeKwinAppmenu*) { PROTO::appMenuKDE->destroyResource(this); });

    m_resource->setSetAddress([this](COrgKdeKwinAppmenu*, const char* service, const char* path) {
        m_service = service ? service : "";
        m_path    = path ? path : "";
        Desktop::View::appMenuChangedForSurface(m_surface.lock());
    });
}

bool CAppMenuKDE::good() {
    return m_resource->resource();
}

CAppMenuKDEProtocol::CAppMenuKDEProtocol(const wl_interface* iface, const int& ver, const std::string& name) : IWaylandProtocol(iface, ver, name) {
    ;
}

void CAppMenuKDEProtocol::bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id) {
    const auto RESOURCE = m_managers.emplace_back(makeUnique<COrgKdeKwinAppmenuManager>(client, ver, id)).get();
    RESOURCE->setOnDestroy([this](COrgKdeKwinAppmenuManager* p) { onManagerResourceDestroy(p->resource()); });
    RESOURCE->setRelease([this](COrgKdeKwinAppmenuManager* p) { onManagerResourceDestroy(p->resource()); });

    RESOURCE->setCreate([this](COrgKdeKwinAppmenuManager* pMgr, uint32_t id, wl_resource* surface) { createAppMenu(pMgr, id, surface); });
}

std::optional<Desktop::View::SWindowAppMenu> CAppMenuKDEProtocol::menuForSurface(const SP<CWLSurfaceResource>& surface) const {
    // the newest object for a surface is the one that counts
    for (const auto& menu : m_menus | std::views::reverse) {
        if (menu->m_surface != surface)
            continue;

        if (menu->m_service.empty() || menu->m_path.empty())
            return std::nullopt;

        return Desktop::View::SWindowAppMenu{
            .type    = Desktop::View::SWindowAppMenu::APPMENU_DBUSMENU,
            .service = menu->m_service,
            .path    = menu->m_path,
        };
    }

    return std::nullopt;
}

void CAppMenuKDEProtocol::onManagerResourceDestroy(wl_resource* res) {
    std::erase_if(m_managers, [&](const auto& other) { return other->resource() == res; });
}

void CAppMenuKDEProtocol::destroyResource(CAppMenuKDE* menu) {
    const auto SURFACE = menu->m_surface.lock();
    std::erase_if(m_menus, [&](const auto& other) { return other.get() == menu; });
    Desktop::View::appMenuChangedForSurface(SURFACE);
}

void CAppMenuKDEProtocol::createAppMenu(COrgKdeKwinAppmenuManager* pMgr, uint32_t id, wl_resource* surface) {
    const auto CLIENT = pMgr->client();
    const auto RESOURCE =
        m_menus.emplace_back(makeUnique<CAppMenuKDE>(makeShared<COrgKdeKwinAppmenu>(CLIENT, pMgr->version(), id), CWLSurfaceResource::fromResource(surface))).get();

    if UNLIKELY (!RESOURCE->good()) {
        pMgr->noMemory();
        m_menus.pop_back();
        return;
    }
}
