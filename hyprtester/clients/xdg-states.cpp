// test client for xdg_toplevel states: usage: xdg-states <state-log-file>
// logs every configure and wm_capabilities; stdin commands: "maximize", "unmaximize", "minimize", "exit"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <format>
#include <poll.h>
#include <print>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include <wayland-client.h>
#include <wayland.hpp>
#include <xdg-shell.hpp>

#include <hyprutils/memory/Casts.hpp>
#include <hyprutils/memory/SharedPtr.hpp>

using namespace Hyprutils::Memory;

static constexpr int BUF_W = 320;
static constexpr int BUF_H = 240;

struct SState {
    wl_display*                    display = nullptr;
    CSharedPointer<CCWlRegistry>   registry;
    CSharedPointer<CCWlCompositor> compositor;
    CSharedPointer<CCWlShm>        shm;
    CSharedPointer<CCXdgWmBase>    xdgWm;

    CSharedPointer<CCWlShmPool>    shmPool;
    CSharedPointer<CCWlBuffer>     shmBuffer;
    int                            shmFD   = -1;
    bool                           hasXRGB = false;

    CSharedPointer<CCWlSurface>    surface;
    CSharedPointer<CCXdgSurface>   xdgSurface;
    CSharedPointer<CCXdgToplevel>  toplevel;

    std::string                    logPath;
    std::FILE*                     log = nullptr;
    std::string                    stdinBuf;
    bool                           shouldExit = false;
};

static std::string stateName(uint32_t state) {
    switch (state) {
        case XDG_TOPLEVEL_STATE_MAXIMIZED: return "maximized";
        case XDG_TOPLEVEL_STATE_FULLSCREEN: return "fullscreen";
        case XDG_TOPLEVEL_STATE_RESIZING: return "resizing";
        case XDG_TOPLEVEL_STATE_ACTIVATED: return "activated";
        case XDG_TOPLEVEL_STATE_TILED_LEFT: return "tiled_left";
        case XDG_TOPLEVEL_STATE_TILED_RIGHT: return "tiled_right";
        case XDG_TOPLEVEL_STATE_TILED_TOP: return "tiled_top";
        case XDG_TOPLEVEL_STATE_TILED_BOTTOM: return "tiled_bottom";
        case XDG_TOPLEVEL_STATE_SUSPENDED: return "suspended";
        default: return std::format("unknown_{}", state);
    }
}

static void logStates(SState& state, wl_array* states) {
    if (!state.log)
        return;

    std::vector<std::string> names;
    if (states) {
        uint32_t* it = sc<uint32_t*>(states->data);
        for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i)
            names.push_back(stateName(it[i]));
    }

    std::string line;
    for (const auto& n : names) {
        if (!line.empty())
            line += ' ';
        line += n;
    }
    if (line.empty())
        line = "none";

    std::fprintf(state.log, "%s\n", line.c_str());
    std::fflush(state.log);
}

static bool bindGlobals(SState& state) {
    state.registry = makeShared<CCWlRegistry>(rc<wl_proxy*>(wl_display_get_registry(state.display)));

    state.registry->setGlobal([&state](CCWlRegistry* registry, uint32_t id, const char* interface, uint32_t version) {
        const std::string INTERFACE = interface;
        if (INTERFACE == "wl_compositor")
            state.compositor =
                makeShared<CCWlCompositor>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wl_compositor_interface, std::min(version, 6U))));
        else if (INTERFACE == "wl_shm") {
            state.shm = makeShared<CCWlShm>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wl_shm_interface, 1)));
            // listen before the roundtrip, the format events arrive during it
            state.shm->setFormat([&state](CCWlShm*, uint32_t format) {
                if (format == WL_SHM_FORMAT_XRGB8888)
                    state.hasXRGB = true;
            });
        } else if (INTERFACE == "xdg_wm_base")
            state.xdgWm = makeShared<CCXdgWmBase>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &xdg_wm_base_interface, std::min(version, 6U))));
    });
    state.registry->setGlobalRemove([](CCWlRegistry*, uint32_t) {});

    // the binds above answer with events (wl_shm.format) only after the first roundtrip has already returned
    wl_display_roundtrip(state.display);
    wl_display_roundtrip(state.display);
    return state.compositor && state.shm && state.xdgWm && state.hasXRGB;
}

static bool createBuffer(SState& state) {
    const size_t      STRIDE = BUF_W * 4;
    const size_t      SIZE   = BUF_H * STRIDE;

    const std::string NAME = std::format("/wl-shm-xdg-states-{}", getpid());
    state.shmFD            = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (state.shmFD < 0)
        return false;

    if (shm_unlink(NAME.c_str()) < 0 || ftruncate(state.shmFD, SIZE) < 0)
        return false;

    state.shmPool   = makeShared<CCWlShmPool>(state.shm->sendCreatePool(state.shmFD, SIZE));
    state.shmBuffer = makeShared<CCWlBuffer>(state.shmPool->sendCreateBuffer(0, BUF_W, BUF_H, STRIDE, WL_SHM_FORMAT_XRGB8888));
    return state.shmBuffer && state.shmBuffer->resource();
}

static bool setupSurface(SState& state) {
    state.xdgWm->setPing([&state](CCXdgWmBase*, uint32_t serial) { state.xdgWm->sendPong(serial); });

    state.surface    = makeShared<CCWlSurface>(state.compositor->sendCreateSurface());
    state.xdgSurface = makeShared<CCXdgSurface>(state.xdgWm->sendGetXdgSurface(state.surface->resource()));
    state.toplevel   = makeShared<CCXdgToplevel>(state.xdgSurface->sendGetToplevel());
    if (!state.surface->resource() || !state.xdgSurface->resource() || !state.toplevel->resource())
        return false;

    state.toplevel->setClose([&state](CCXdgToplevel*) { state.shouldExit = true; });
    state.toplevel->setWmCapabilities([&state](CCXdgToplevel*, wl_array* caps) {
        std::string line = "caps:";
        uint32_t*   it   = sc<uint32_t*>(caps->data);
        for (size_t i = 0; i < caps->size / sizeof(uint32_t); ++i) {
            switch (it[i]) {
                case XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE: line += " maximize"; break;
                case XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN: line += " fullscreen"; break;
                case XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE: line += " minimize"; break;
                case XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU: line += " window_menu"; break;
                default: line += std::format(" unknown_{}", it[i]);
            }
        }
        std::fprintf(state.log, "%s\n", line.c_str());
        std::fflush(state.log);
    });
    state.toplevel->setConfigure([&state](CCXdgToplevel*, int32_t, int32_t, wl_array* states) { logStates(state, states); });

    state.xdgSurface->setConfigure([&state](CCXdgSurface*, uint32_t serial) {
        if (!state.shmBuffer && !createBuffer(state)) {
            state.shouldExit = true;
            return;
        }

        state.xdgSurface->sendAckConfigure(serial);
        state.surface->sendAttach(state.shmBuffer.get(), 0, 0);
        state.surface->sendCommit();
    });

    state.toplevel->sendSetTitle("XDG states test client");
    state.toplevel->sendSetAppId("xdg-states");

    // initial commit without a buffer, the compositor answers with the first configure
    state.surface->sendAttach(nullptr, 0, 0);
    state.surface->sendCommit();
    return true;
}

static void handleStdin(SState& state) {
    char          buf[256];
    const ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n <= 0) {
        state.shouldExit = true;
        return;
    }

    state.stdinBuf.append(buf, n);
    size_t pos = 0;
    while (true) {
        const auto nl = state.stdinBuf.find('\n', pos);
        if (nl == std::string::npos)
            break;

        const std::string cmd = state.stdinBuf.substr(pos, nl - pos);
        pos                   = nl + 1;

        if (cmd == "maximize")
            state.toplevel->sendSetMaximized();
        else if (cmd == "unmaximize")
            state.toplevel->sendUnsetMaximized();
        else if (cmd == "minimize")
            state.toplevel->sendSetMinimized();
        else if (cmd == "exit")
            state.shouldExit = true;
    }
    state.stdinBuf.erase(0, pos);
}

static void disconnect(SState& state) {
    const auto DISPLAY = state.display;
    if (state.log)
        std::fclose(state.log);
    state.log = nullptr;

    state.toplevel.reset();
    state.xdgSurface.reset();
    state.surface.reset();
    state.shmBuffer.reset();
    state.shmPool.reset();
    state.xdgWm.reset();
    state.shm.reset();
    state.compositor.reset();
    state.registry.reset();

    if (state.shmFD >= 0)
        close(state.shmFD);

    if (DISPLAY) {
        wl_display_flush(DISPLAY);
        wl_display_disconnect(DISPLAY);
    }
    state.display = nullptr;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::println("usage: xdg-states <state-log-file>");
        return 1;
    }

    SState state{};
    state.logPath = argv[1];
    state.log     = std::fopen(state.logPath.c_str(), "w");
    if (!state.log) {
        std::println("failed to open {}", state.logPath);
        return 1;
    }

    state.display = wl_display_connect(nullptr);
    if (!state.display) {
        std::println("failed to connect to Wayland display");
        disconnect(state);
        return 1;
    }

    if (!bindGlobals(state) || !setupSurface(state)) {
        std::println("failed to set up test surface");
        disconnect(state);
        return 1;
    }

    wl_display_flush(state.display);
    while (!state.shouldExit) {
        while (wl_display_prepare_read(state.display) != 0)
            wl_display_dispatch_pending(state.display);
        wl_display_flush(state.display);

        pollfd fds[2] = {
            {.fd = wl_display_get_fd(state.display), .events = POLLIN, .revents = 0},
            {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
        };
        const int ret = poll(fds, 2, -1);
        if (ret < 0) {
            wl_display_cancel_read(state.display);
            if (errno == EINTR)
                continue;
            break;
        }

        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(state.display) == -1)
                state.shouldExit = true;
        } else
            wl_display_cancel_read(state.display);

        if (wl_display_dispatch_pending(state.display) == -1)
            state.shouldExit = true;

        if (fds[1].revents & (POLLIN | POLLHUP))
            handleStdin(state);
    }

    disconnect(state);
    return 0;
}
