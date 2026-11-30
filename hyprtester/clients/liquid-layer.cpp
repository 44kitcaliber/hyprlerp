// Hyprtester client: a layer surface whose alpha is four separate glass panes.
// Used to prove the Liquid layer rule, the mask/SDF rebuild counter and cache.
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <print>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland.hpp>
#include <wlr-layer-shell-unstable-v1.hpp>

#include <hyprutils/memory/Casts.hpp>
#include <hyprutils/memory/SharedPtr.hpp>

using namespace Hyprutils::Memory;

static int                   triggerPipe[2] = {-1, -1};
static volatile sig_atomic_t g_lastSignal   = 0;

static void                  onSignal(int sig) {
    g_lastSignal = sig;
    if (triggerPipe[1] >= 0) {
        const char byte = 'x';
        (void)write(triggerPipe[1], &byte, 1);
    }
}

struct SState {
    wl_display*                          display = nullptr;
    CSharedPointer<CCWlRegistry>         registry;
    CSharedPointer<CCWlCompositor>       compositor;
    CSharedPointer<CCWlShm>              shm;
    CSharedPointer<CCZwlrLayerShellV1>   layerShell;
    CSharedPointer<CCWlSurface>          surface;
    CSharedPointer<CCZwlrLayerSurfaceV1> layerSurface;
    CSharedPointer<CCWlShmPool>          pool;
    CSharedPointer<CCWlBuffer>           buffer;
    int                                  fd         = -1;
    void*                                data       = nullptr;
    size_t                               size       = 0;
    uint32_t                             width      = 900;
    uint32_t                             height     = 420;
    bool                                 configured = false;

    // Full-screen striped backdrop on the background layer.
    CSharedPointer<CCWlSurface>          backdropSurface;
    CSharedPointer<CCZwlrLayerSurfaceV1> backdropLayer;
    CSharedPointer<CCWlShmPool>          backdropPool;
    CSharedPointer<CCWlBuffer>           backdropBuffer;
    int                                  backdropFd         = -1;
    void*                                backdropData       = nullptr;
    size_t                               backdropSize       = 0;
    uint32_t                             backdropWidth      = 1920;
    uint32_t                             backdropHeight     = 1080;
    bool                                 backdropConfigured = false;
};

static void fillPanes(SState& state) {
    auto* pixels = static_cast<uint32_t*>(state.data);
    std::fill(pixels, pixels + state.size / 4, 0u);

    // Antialiased rounded panes like the shell paints them: a dock bar, a
    // Control Center tile, a round button, and a pane with opaque "text".
    auto roundBox = [](float px, float py, float x0, float y0, float x1, float y1, float r) {
        const float cx = (x0 + x1) * 0.5F, cy = (y0 + y1) * 0.5F;
        const float hx = (x1 - x0) * 0.5F - r, hy = (y1 - y0) * 0.5F - r;
        const float dx = std::max(std::abs(px - cx) - hx, 0.F), dy = std::max(std::abs(py - cy) - hy, 0.F);
        const float ox = std::min(std::max(std::abs(px - cx) - hx, std::abs(py - cy) - hy), 0.F);
        return std::sqrt(dx * dx + dy * dy) + ox - r;
    };
    struct SPane {
        float x0, y0, x1, y1, r;
    };
    const SPane PANES[] = {{20, 20, 620, 120, 28}, {20, 160, 240, 380, 32}, {280, 180, 420, 320, 70}, {460, 160, 880, 400, 24}};

    for (uint32_t y = 0; y < state.height; ++y) {
        for (uint32_t x = 0; x < state.width; ++x) {
            float cov = 0.F;
            for (const auto& P : PANES)
                cov = std::max(cov, std::clamp(0.5F - roundBox(x + 0.5F, y + 0.5F, P.x0, P.y0, P.x1, P.y1, P.r), 0.F, 1.F));
            // decoration:lerp_liquid:shape_color (default rgba(80,80,80,3d)), premultiplied.
            float a = cov * (61.F / 255.F), c = a * (128.F / 255.F);
            // Opaque white "text" bars inside the last pane.
            if (x >= 500 && x < 840 && ((y >= 200 && y < 214) || (y >= 240 && y < 254) || (y >= 280 && y < 294)) && cov > 0.F)
                a = c = 1.F;
            const uint32_t A = std::lround(a * 255.F), C = std::lround(c * 255.F);
            pixels[y * state.width + x] = (A << 24) | (C << 16) | (C << 8) | C;
        }
    }

    if (state.buffer)
        state.buffer->sendDestroy();
    state.buffer = makeShared<CCWlBuffer>(state.pool->sendCreateBuffer(0, state.width, state.height, state.width * 4, WL_SHM_FORMAT_ARGB8888));
}

static bool createShm(SState& state) {
    state.size = sc<size_t>(state.width) * state.height * 4;
    state.fd   = memfd_create("liquid-layer", MFD_CLOEXEC);
    if (state.fd < 0 || ftruncate(state.fd, state.size) < 0)
        return false;

    state.data = mmap(nullptr, state.size, PROT_READ | PROT_WRITE, MAP_SHARED, state.fd, 0);
    if (state.data == MAP_FAILED)
        return false;

    state.pool = makeShared<CCWlShmPool>(state.shm->sendCreatePool(state.fd, state.size));
    return state.pool && state.pool->resource();
}

static void attachAndCommit(SState& state) {
    fillPanes(state);
    state.surface->sendAttach(state.buffer.get(), 0, 0);
    state.surface->sendDamage(0, 0, state.width, state.height);
    state.surface->sendCommit();
}

static void fillStripes(SState& state) {
    auto* pixels = static_cast<uint32_t*>(state.backdropData);
    for (uint32_t y = 0; y < state.backdropHeight; ++y) {
        for (uint32_t x = 0; x < state.backdropWidth; ++x)
            pixels[y * state.backdropWidth + x] = (((x + y) / 24) % 2) ? 0xFFF0F0F0u : (((x / 96 + y / 96) % 2) ? 0xFF2050C0u : 0xFF181818u);
    }
}

static bool createBackdropShm(SState& state) {
    state.backdropSize = sc<size_t>(state.backdropWidth) * state.backdropHeight * 4;
    state.backdropFd   = memfd_create("liquid-backdrop", MFD_CLOEXEC);
    if (state.backdropFd < 0 || ftruncate(state.backdropFd, state.backdropSize) < 0)
        return false;

    state.backdropData = mmap(nullptr, state.backdropSize, PROT_READ | PROT_WRITE, MAP_SHARED, state.backdropFd, 0);
    if (state.backdropData == MAP_FAILED)
        return false;

    state.backdropPool = makeShared<CCWlShmPool>(state.shm->sendCreatePool(state.backdropFd, state.backdropSize));
    return state.backdropPool && state.backdropPool->resource();
}

static void attachBackdrop(SState& state) {
    fillStripes(state);
    if (state.backdropBuffer)
        state.backdropBuffer->sendDestroy();
    state.backdropBuffer =
        makeShared<CCWlBuffer>(state.backdropPool->sendCreateBuffer(0, state.backdropWidth, state.backdropHeight, state.backdropWidth * 4, WL_SHM_FORMAT_ARGB8888));
    state.backdropSurface->sendAttach(state.backdropBuffer.get(), 0, 0);
    state.backdropSurface->sendDamage(0, 0, state.backdropWidth, state.backdropHeight);
    state.backdropSurface->sendCommit();
}

int main() {
    if (pipe2(triggerPipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        std::println("could not create trigger pipe");
        return 1;
    }

    struct sigaction action = {};
    action.sa_handler       = onSignal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGUSR1, &action, nullptr);
    sigaction(SIGUSR2, &action, nullptr);

    SState state;
    state.display = wl_display_connect(nullptr);
    if (!state.display) {
        std::println("no Wayland display");
        return 1;
    }

    state.registry = makeShared<CCWlRegistry>((wl_proxy*)wl_display_get_registry(state.display));
    state.registry->setGlobal([&](CCWlRegistry*, uint32_t id, const char* name, uint32_t version) {
        const std::string NAME = name;
        if (NAME == "wl_compositor")
            state.compositor = makeShared<CCWlCompositor>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &wl_compositor_interface, 4));
        else if (NAME == "wl_shm")
            state.shm = makeShared<CCWlShm>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &wl_shm_interface, 1));
        else if (NAME == "zwlr_layer_shell_v1")
            state.layerShell = makeShared<CCZwlrLayerShellV1>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &zwlr_layer_shell_v1_interface, 1));
    });
    wl_display_roundtrip(state.display);

    if (!state.compositor || !state.shm || !state.layerShell) {
        std::println("missing layer-shell protocols");
        return 1;
    }

    state.surface      = makeShared<CCWlSurface>(state.compositor->sendCreateSurface());
    state.layerSurface = makeShared<CCZwlrLayerSurfaceV1>(
        state.layerShell->sendGetLayerSurface(state.surface->resource(), nullptr, static_cast<zwlrLayerShellV1Layer>(ZWLR_LAYER_SHELL_V1_LAYER_TOP), "liquid-test"));
    if (!state.layerSurface || !state.layerSurface->resource())
        return 1;

    state.layerSurface->setConfigure([&](CCZwlrLayerSurfaceV1*, uint32_t serial, uint32_t w, uint32_t h) {
        if (w > 0)
            state.width = w;
        if (h > 0)
            state.height = h;

        if (!state.pool && !createShm(state))
            return;

        state.layerSurface->sendAckConfigure(serial);
        state.configured = true;
        attachAndCommit(state);
        std::println("started");
        std::fflush(stdout);
    });

    state.layerSurface->sendSetSize(state.width, state.height);
    state.layerSurface->sendSetAnchor(static_cast<zwlrLayerSurfaceV1Anchor>(ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT));
    state.layerSurface->sendSetExclusiveZone(0);
    state.layerSurface->sendSetKeyboardInteractivity(static_cast<zwlrLayerSurfaceV1KeyboardInteractivity>(ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE));
    state.surface->sendCommit();

    state.backdropSurface = makeShared<CCWlSurface>(state.compositor->sendCreateSurface());
    state.backdropLayer   = makeShared<CCZwlrLayerSurfaceV1>(state.layerShell->sendGetLayerSurface(
        state.backdropSurface->resource(), nullptr, static_cast<zwlrLayerShellV1Layer>(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND), "liquid-backdrop"));
    if (!state.backdropLayer || !state.backdropLayer->resource())
        return 1;

    state.backdropLayer->setConfigure([&](CCZwlrLayerSurfaceV1*, uint32_t serial, uint32_t w, uint32_t h) {
        if (w > 0)
            state.backdropWidth = w;
        if (h > 0)
            state.backdropHeight = h;
        if (!state.backdropPool && !createBackdropShm(state))
            return;
        state.backdropLayer->sendAckConfigure(serial);
        state.backdropConfigured = true;
        attachBackdrop(state);
        std::println("backdrop started");
        std::fflush(stdout);
    });
    state.backdropLayer->sendSetSize(0, 0);
    state.backdropLayer->sendSetAnchor(static_cast<zwlrLayerSurfaceV1Anchor>(ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                                             ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT));
    state.backdropLayer->sendSetExclusiveZone(-1);
    state.backdropLayer->sendSetKeyboardInteractivity(static_cast<zwlrLayerSurfaceV1KeyboardInteractivity>(ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE));
    state.backdropSurface->sendCommit();

    for (;;) {
        struct pollfd fds[2] = {
            {.fd = wl_display_get_fd(state.display), .events = POLLIN},
            {.fd = triggerPipe[0], .events = POLLIN},
        };

        const int ready = poll(fds, 2, 100);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }

        if (fds[1].revents & POLLIN) {
            char bytes[32];
            while (read(triggerPipe[0], bytes, sizeof(bytes)) > 0) {}
            if (state.configured) {
                if (g_lastSignal == SIGUSR2)
                    state.surface->sendCommit(); // no attach, no damage: an empty commit
                else
                    attachAndCommit(state);
            }
            g_lastSignal = 0;
        }

        if (fds[0].revents & POLLIN)
            wl_display_dispatch(state.display);
        else
            wl_display_dispatch_pending(state.display);
        wl_display_flush(state.display);
    }

    return 0;
}
