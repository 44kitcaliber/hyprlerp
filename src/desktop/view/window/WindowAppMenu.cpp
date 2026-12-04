#include "WindowAppMenu.hpp"
#include "Window.hpp"
#include "../WLSurface.hpp"
#include "../../../protocols/AppMenuKDE.hpp"
#include "../../../protocols/GtkShell.hpp"

std::optional<Desktop::View::SWindowAppMenu> Desktop::View::appMenuForSurface(SP<CWLSurfaceResource> surface) {
    if (!surface)
        return std::nullopt;

    if (PROTO::appMenuKDE) {
        if (auto menu = PROTO::appMenuKDE->menuForSurface(surface); menu.has_value())
            return menu;
    }

    if (PROTO::gtkShell)
        return PROTO::gtkShell->menuForSurface(surface);

    return std::nullopt;
}

void Desktop::View::appMenuChangedForSurface(SP<CWLSurfaceResource> surface) {
    const auto HLSURFACE = CWLSurface::fromResource(surface);
    if (!HLSURFACE)
        return;

    // the window picks the new value up when it maps if it isn't one yet
    const auto WINDOW = CWindow::fromView(HLSURFACE->view());
    if (!WINDOW)
        return;

    WINDOW->updateAppMenu();
}
