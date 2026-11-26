#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <string>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland.hpp>
#include <hyprland-global-shortcuts-v1.hpp>

#include <hyprutils/memory/Casts.hpp>
#include <hyprutils/memory/SharedPtr.hpp>

using namespace Hyprutils::Memory;

namespace {
    struct SState {
        wl_display*                                        display = nullptr;
        CSharedPointer<CCWlRegistry>                       registry;
        CSharedPointer<CCHyprlandGlobalShortcutsManagerV1> manager;
        CSharedPointer<CCHyprlandGlobalShortcutV1>         shortcut;

        std::FILE*                                         log = nullptr;
        std::string                                        stdinBuf;
        bool                                               shouldExit = false;
    };
}

static void logLine(SState& state, const char* line) {
    if (!state.log)
        return;

    std::fprintf(state.log, "%s\n", line);
    std::fflush(state.log);
}

static bool bindRegistry(SState& state) {
    state.registry = makeShared<CCWlRegistry>(rc<wl_proxy*>(wl_display_get_registry(state.display)));
    state.registry->setGlobal([&](CCWlRegistry*, uint32_t id, const char* name, uint32_t version) {
        if (std::strcmp(name, "hyprland_global_shortcuts_manager_v1") != 0)
            return;
        state.manager = makeShared<CCHyprlandGlobalShortcutsManagerV1>(
            rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(state.registry->resource()), id, &hyprland_global_shortcuts_manager_v1_interface, 1)));
    });
    wl_display_roundtrip(state.display);
    return state.manager != nullptr;
}

static void handleStdin(SState& state) {
    char          buf[256];
    const ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n <= 0) {
        state.shouldExit = true;
        return;
    }

    state.stdinBuf.append(buf, sc<size_t>(n));
    size_t pos = 0;
    while (true) {
        const auto nl = state.stdinBuf.find('\n', pos);
        if (nl == std::string::npos)
            break;

        const std::string cmd = state.stdinBuf.substr(pos, nl - pos);
        pos                   = nl + 1;

        if (cmd == "destroy") {
            if (state.shortcut) {
                state.shortcut->sendDestroy();
                state.shortcut.reset();
                wl_display_flush(state.display);
            }
        } else if (cmd == "exit") {
            state.shouldExit = true;
        }
    }
    state.stdinBuf.erase(0, pos);
}

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr, "usage: global-shortcut [event-log-file]\n");
        return 1;
    }

    SState state;
    if (argc == 2) {
        state.log = std::fopen(argv[1], "w");
        if (!state.log) {
            std::fprintf(stderr, "failed to open %s\n", argv[1]);
            return 1;
        }
    }

    state.display = wl_display_connect(nullptr);
    if (!state.display) {
        std::fprintf(stderr, "failed to connect to Wayland\n");
        if (state.log)
            std::fclose(state.log);
        return 1;
    }

    if (!bindRegistry(state)) {
        std::fprintf(stderr, "hyprland_global_shortcuts_manager_v1 is not available\n");
        wl_display_disconnect(state.display);
        if (state.log)
            std::fclose(state.log);
        return 1;
    }

    state.shortcut = makeShared<CCHyprlandGlobalShortcutV1>(state.manager->sendRegisterShortcut("query", "lume.test", "hyprtester query", ""));
    if (!state.shortcut || !state.shortcut->resource()) {
        std::fprintf(stderr, "register_shortcut failed\n");
        wl_display_disconnect(state.display);
        if (state.log)
            std::fclose(state.log);
        return 1;
    }

    state.shortcut->setPressed([&](CCHyprlandGlobalShortcutV1*, uint32_t, uint32_t, uint32_t) { logLine(state, "pressed"); });
    state.shortcut->setReleased([&](CCHyprlandGlobalShortcutV1*, uint32_t, uint32_t, uint32_t) { logLine(state, "released"); });

    if (wl_display_roundtrip(state.display) < 0) {
        std::fprintf(stderr, "register_shortcut failed\n");
        state.shortcut.reset();
        state.manager.reset();
        state.registry.reset();
        wl_display_disconnect(state.display);
        if (state.log)
            std::fclose(state.log);
        return 1;
    }

    std::puts("started");
    std::fflush(stdout);

    if (argc == 1) {
        while (wl_display_dispatch(state.display) != -1) {}
    } else {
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
    }

    state.shortcut.reset();
    state.manager.reset();
    state.registry.reset();
    wl_display_flush(state.display);
    wl_display_disconnect(state.display);
    if (state.log)
        std::fclose(state.log);
    return 0;
}
