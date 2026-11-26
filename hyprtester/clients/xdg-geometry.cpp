// test client with a client-decorated 300x300 toplevel and xdg_surface geometry offset: usage: xdg-geometry [fractional]
// stdin commands: "capture <output> <file>", "exit"; $XDG_GEOMETRY_POINTER_LOG logs pointer events

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <fcntl.h>
#include <format>
#include <map>
#include <poll.h>
#include <print>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include <wayland-client.h>
#include <wayland.hpp>
#include <fractional-scale-v1.hpp>
#include <viewporter.hpp>
#include <wlr-screencopy-unstable-v1.hpp>
#include <xdg-shell.hpp>

#include <hyprutils/memory/Casts.hpp>
#include <hyprutils/memory/SharedPtr.hpp>

using namespace Hyprutils::Memory;

static constexpr int BUF_W  = 300;
static constexpr int BUF_H  = 300;
static constexpr int MARGIN = 20;

struct SCapture {
    std::string                             file;
    CSharedPointer<CCZwlrScreencopyFrameV1> frame;
    CSharedPointer<CCWlShmPool>             pool;
    CSharedPointer<CCWlBuffer>              buffer;
    int                                     fd     = -1;
    uint32_t                                format = 0, w = 0, h = 0, stride = 0, flags = 0;
    void*                                   data = nullptr;
    size_t                                  size = 0;
};

struct SState {
    wl_display*                                       display = nullptr;
    CSharedPointer<CCWlRegistry>                      registry;
    CSharedPointer<CCWlCompositor>                    compositor;
    CSharedPointer<CCWlSeat>                          seat;
    CSharedPointer<CCWlPointer>                       pointer;
    CSharedPointer<CCWlShm>                           shm;
    CSharedPointer<CCXdgWmBase>                       xdgWm;
    CSharedPointer<CCZwlrScreencopyManagerV1>         screencopy;
    CSharedPointer<CCWpFractionalScaleManagerV1>      fractionalMgr;
    CSharedPointer<CCWpViewporter>                    viewporter;
    CSharedPointer<CCWpFractionalScaleV1>             fractional;
    CSharedPointer<CCWpViewport>                      viewport;
    bool                                              fractionalMode = false;
    uint32_t                                          preferredScale = 0; // 120ths
    uint32_t                                          bufferScale    = 0; // the scale the current buffer was made for
    uint32_t                                          pendingSerial  = 0;
    bool                                              configured     = false;
    std::map<std::string, CSharedPointer<CCWlOutput>> outputs; // by name
    std::vector<CSharedPointer<CCWlOutput>>           pendingOutputs;

    CSharedPointer<CCWlShmPool>                       shmPool;
    CSharedPointer<CCWlBuffer>                        shmBuffer;
    int                                               shmFD   = -1;
    bool                                              hasXRGB = false;

    CSharedPointer<CCWlSurface>                       surface;
    CSharedPointer<CCXdgSurface>                      xdgSurface;
    CSharedPointer<CCXdgToplevel>                     toplevel;

    std::vector<SCapture*>                            captures;
    std::string                                       stdinBuf;
    bool                                              shouldExit = false;
};

static void writeStatus(const std::string& file, bool ok) {
    if (auto* f = std::fopen((file + ".status").c_str(), "w")) {
        std::fprintf(f, "%s\n", ok ? "done" : "failed");
        std::fclose(f);
    }
}

static void logPointer(const std::string& line) {
    static const char* PATH = std::getenv("XDG_GEOMETRY_POINTER_LOG");
    if (!PATH)
        return;
    if (auto* f = std::fopen(PATH, "a")) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fclose(f);
    }
}

static void setupPointer(SState& state) {
    if (!state.seat)
        return;

    state.seat->setCapabilities([&state](CCWlSeat*, wl_seat_capability caps) {
        if (!(caps & WL_SEAT_CAPABILITY_POINTER) || state.pointer)
            return;

        state.pointer = makeShared<CCWlPointer>(state.seat->sendGetPointer());
        state.pointer->setEnter(
            [](CCWlPointer*, uint32_t, wl_proxy*, wl_fixed_t x, wl_fixed_t y) { logPointer(std::format("enter {:.2f} {:.2f}", wl_fixed_to_double(x), wl_fixed_to_double(y))); });
        state.pointer->setMotion(
            [](CCWlPointer*, uint32_t, wl_fixed_t x, wl_fixed_t y) { logPointer(std::format("motion {:.2f} {:.2f}", wl_fixed_to_double(x), wl_fixed_to_double(y))); });
        state.pointer->setButton([](CCWlPointer*, uint32_t, uint32_t, uint32_t button, wl_pointer_button_state st) {
            logPointer(std::format("button {} {}", button, st == WL_POINTER_BUTTON_STATE_PRESSED ? 1 : 0));
        });
    });
}

static bool bindGlobals(SState& state) {
    state.registry = makeShared<CCWlRegistry>(rc<wl_proxy*>(wl_display_get_registry(state.display)));

    state.registry->setGlobal([&state](CCWlRegistry* registry, uint32_t id, const char* interface, uint32_t version) {
        const std::string INTERFACE = interface;
        if (INTERFACE == "wl_compositor")
            state.compositor =
                makeShared<CCWlCompositor>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wl_compositor_interface, std::min(version, 6U))));
        else if (INTERFACE == "wl_seat")
            state.seat = makeShared<CCWlSeat>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wl_seat_interface, std::min(version, 5U))));
        else if (INTERFACE == "wl_shm") {
            state.shm = makeShared<CCWlShm>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wl_shm_interface, 1)));
            state.shm->setFormat([&state](CCWlShm*, uint32_t format) {
                if (format == WL_SHM_FORMAT_XRGB8888)
                    state.hasXRGB = true;
            });
        } else if (INTERFACE == "xdg_wm_base")
            state.xdgWm = makeShared<CCXdgWmBase>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &xdg_wm_base_interface, std::min(version, 6U))));
        else if (INTERFACE == "zwlr_screencopy_manager_v1")
            state.screencopy = makeShared<CCZwlrScreencopyManagerV1>(
                rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &zwlr_screencopy_manager_v1_interface, std::min(version, 3U))));
        else if (INTERFACE == "wp_fractional_scale_manager_v1")
            state.fractionalMgr =
                makeShared<CCWpFractionalScaleManagerV1>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wp_fractional_scale_manager_v1_interface, 1)));
        else if (INTERFACE == "wp_viewporter")
            state.viewporter = makeShared<CCWpViewporter>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wp_viewporter_interface, 1)));
        else if (INTERFACE == "wl_output") {
            auto  out = makeShared<CCWlOutput>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wl_output_interface, std::min(version, 4U))));
            auto* o   = out.get();
            out->setName([&state, o](CCWlOutput*, const char* name) {
                for (auto const& p : state.pendingOutputs) {
                    if (p.get() == o)
                        state.outputs[name] = p;
                }
            });
            state.pendingOutputs.emplace_back(out);
        }
    });
    state.registry->setGlobalRemove([](CCWlRegistry*, uint32_t) {});

    wl_display_roundtrip(state.display);
    setupPointer(state);
    wl_display_roundtrip(state.display);
    wl_display_roundtrip(state.display);
    return state.compositor && state.shm && state.xdgWm && state.hasXRGB && state.screencopy && !state.outputs.empty() &&
        (!state.fractionalMode || (state.fractionalMgr && state.viewporter));
}

static bool createBuffer(SState& state) {
    const size_t      STRIDE = BUF_W * 4;
    const size_t      SIZE   = BUF_H * STRIDE;

    const std::string NAME = std::format("/wl-shm-xdg-geometry-{}", getpid());
    state.shmFD            = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (state.shmFD < 0)
        return false;

    if (shm_unlink(NAME.c_str()) < 0 || ftruncate(state.shmFD, SIZE) < 0)
        return false;

    void* data = mmap(nullptr, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, state.shmFD, 0);
    if (data == MAP_FAILED)
        return false;

    // XRGB8888: 0xAARRGGBB. Margin: pure red. Inner: pure green.
    auto* px = sc<uint32_t*>(data);
    for (int y = 0; y < BUF_H; ++y) {
        for (int x = 0; x < BUF_W; ++x) {
            const bool INNER  = x >= MARGIN && x < BUF_W - MARGIN && y >= MARGIN && y < BUF_H - MARGIN;
            px[y * BUF_W + x] = INNER ? 0xFF00FF00 : 0xFFFF0000;
        }
    }
    munmap(data, SIZE);

    state.shmPool   = makeShared<CCWlShmPool>(state.shm->sendCreatePool(state.shmFD, SIZE));
    state.shmBuffer = makeShared<CCWlBuffer>(state.shmPool->sendCreateBuffer(0, BUF_W, BUF_H, STRIDE, WL_SHM_FORMAT_XRGB8888));
    return state.shmBuffer && state.shmBuffer->resource();
}

static constexpr int FRAC_LOGICAL = 300;
static constexpr int FRAC_OFFSET  = 25;
static constexpr int FRAC_SIZE    = 250;

// (re)creates a black/white checkerboard buffer at the preferred scale and commits it with viewport destination + window geometry
static void commitFractional(SState& state) {
    if (!state.configured)
        return;

    // the compositor only tells the preferred scale once the surface is mapped, so map at scale 1 first and re-commit when it arrives
    const uint32_t    SCALE120 = state.preferredScale ? state.preferredScale : 120;

    const int         PX     = std::lround(FRAC_LOGICAL * (SCALE120 / 120.0));
    const size_t      STRIDE = PX * 4;
    const size_t      SIZE   = PX * STRIDE;

    const std::string NAME = std::format("/wl-shm-xdg-geometry-frac-{}-{}", getpid(), SCALE120);
    const int         FD   = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (FD < 0 || shm_unlink(NAME.c_str()) < 0 || ftruncate(FD, SIZE) < 0) {
        state.shouldExit = true;
        return;
    }
    void* data = mmap(nullptr, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, FD, 0);
    if (data == MAP_FAILED) {
        state.shouldExit = true;
        return;
    }
    auto* px = sc<uint32_t*>(data);
    for (int y = 0; y < PX; ++y)
        for (int x = 0; x < PX; ++x)
            px[y * PX + x] = ((x + y) & 1) ? 0xFFFFFFFF : 0xFF000000;
    munmap(data, SIZE);

    state.shmPool   = makeShared<CCWlShmPool>(state.shm->sendCreatePool(FD, SIZE));
    state.shmBuffer = makeShared<CCWlBuffer>(state.shmPool->sendCreateBuffer(0, PX, PX, STRIDE, WL_SHM_FORMAT_XRGB8888));
    close(FD);
    state.bufferScale = SCALE120;

    state.viewport->sendSetDestination(FRAC_LOGICAL, FRAC_LOGICAL);
    state.xdgSurface->sendSetWindowGeometry(FRAC_OFFSET, FRAC_OFFSET, FRAC_SIZE, FRAC_SIZE);
    state.surface->sendAttach(state.shmBuffer.get(), 0, 0);
    state.surface->sendCommit();
}

static bool setupSurface(SState& state) {
    state.xdgWm->setPing([&state](CCXdgWmBase*, uint32_t serial) { state.xdgWm->sendPong(serial); });

    state.surface    = makeShared<CCWlSurface>(state.compositor->sendCreateSurface());
    state.xdgSurface = makeShared<CCXdgSurface>(state.xdgWm->sendGetXdgSurface(state.surface->resource()));
    state.toplevel   = makeShared<CCXdgToplevel>(state.xdgSurface->sendGetToplevel());
    if (!state.surface->resource() || !state.xdgSurface->resource() || !state.toplevel->resource())
        return false;

    state.toplevel->setClose([&state](CCXdgToplevel*) { state.shouldExit = true; });

    if (state.fractionalMode) {
        state.fractional = makeShared<CCWpFractionalScaleV1>(state.fractionalMgr->sendGetFractionalScale(state.surface->resource()));
        state.viewport   = makeShared<CCWpViewport>(state.viewporter->sendGetViewport(state.surface->resource()));
        state.fractional->setPreferredScale([&state](CCWpFractionalScaleV1*, uint32_t scale) {
            state.preferredScale = scale;
            if (state.configured && scale != state.bufferScale)
                commitFractional(state);
        });
    }

    state.xdgSurface->setConfigure([&state](CCXdgSurface*, uint32_t serial) {
        if (state.fractionalMode) {
            state.xdgSurface->sendAckConfigure(serial);
            state.configured = true;
            commitFractional(state);
            return;
        }

        if (!state.shmBuffer && !createBuffer(state)) {
            state.shouldExit = true;
            return;
        }

        // Always the same 300x300 buffer, whatever the compositor suggests: a fixed CSD window.
        state.xdgSurface->sendSetWindowGeometry(MARGIN, MARGIN, BUF_W - 2 * MARGIN, BUF_H - 2 * MARGIN);
        state.xdgSurface->sendAckConfigure(serial);
        state.surface->sendAttach(state.shmBuffer.get(), 0, 0);
        state.surface->sendCommit();
    });

    state.toplevel->sendSetTitle("XDG geometry test client");
    state.toplevel->sendSetAppId("xdg-geometry");

    // initial commit without a buffer, the compositor answers with the first configure
    state.surface->sendAttach(nullptr, 0, 0);
    state.surface->sendCommit();
    return true;
}

static void finishCapture(SState& state, SCapture* c, bool ok) {
    if (ok && c->data) {
        if (auto* f = std::fopen(c->file.c_str(), "wb")) {
            std::fprintf(f, "%u %u\n", c->w, c->h);
            // formats: wl_shm 0/1 (ARGB/XRGB8888) are B,G,R,A in memory; fourcc XB24/AB24 (XBGR/ABGR8888) are R,G,B,A in memory
            const bool BGR_ORDER = c->format == WL_SHM_FORMAT_ARGB8888 || c->format == WL_SHM_FORMAT_XRGB8888;
            const bool RGB_ORDER = c->format == 0x34324258 || c->format == 0x34324241;
            ok                   = BGR_ORDER || RGB_ORDER;
            for (uint32_t row = 0; ok && row < c->h; ++row) {
                const uint32_t SRCROW = (c->flags & 1 /* y_invert */) ? c->h - 1 - row : row;
                const auto*    src    = sc<const uint8_t*>(c->data) + SRCROW * c->stride;
                for (uint32_t x = 0; x < c->w; ++x) {
                    const uint8_t* p      = src + x * 4;
                    const uint8_t  out[4] = {BGR_ORDER ? p[2] : p[0], p[1], BGR_ORDER ? p[0] : p[2], 255};
                    std::fwrite(out, 1, 4, f);
                }
            }
            std::fclose(f);
        } else
            ok = false;
    }

    writeStatus(c->file, ok);
    if (c->data)
        munmap(c->data, c->size);
    c->data = nullptr;
    if (c->fd >= 0)
        close(c->fd);
    c->fd = -1;
}

static void startCapture(SState& state, const std::string& outputName, const std::string& file) {
    const auto IT = state.outputs.find(outputName);
    if (IT == state.outputs.end()) {
        writeStatus(file, false);
        return;
    }

    auto* c  = new SCapture();
    c->file  = file;
    c->frame = makeShared<CCZwlrScreencopyFrameV1>(state.screencopy->sendCaptureOutput(0, IT->second->resource()));
    state.captures.emplace_back(c);

    c->frame->setBuffer([c](CCZwlrScreencopyFrameV1*, uint32_t format, uint32_t w, uint32_t h, uint32_t stride) {
        c->format = format;
        c->w      = w;
        c->h      = h;
        c->stride = stride;
    });
    c->frame->setFlags([c](CCZwlrScreencopyFrameV1*, zwlrScreencopyFrameV1Flags flags) { c->flags = flags; });
    c->frame->setLinuxDmabuf([](CCZwlrScreencopyFrameV1*, uint32_t, uint32_t, uint32_t) {});
    c->frame->setDamage([](CCZwlrScreencopyFrameV1*, uint32_t, uint32_t, uint32_t, uint32_t) {});
    c->frame->setBufferDone([&state, c](CCZwlrScreencopyFrameV1*) {
        c->size                = sc<size_t>(c->stride) * c->h;
        const std::string NAME = std::format("/wl-shm-xdg-geometry-cap-{}", getpid());
        c->fd                  = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
        if (c->fd < 0) {
            finishCapture(state, c, false);
            return;
        }
        shm_unlink(NAME.c_str());
        if (ftruncate(c->fd, c->size) < 0) {
            finishCapture(state, c, false);
            return;
        }
        c->data = mmap(nullptr, c->size, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd, 0);
        if (c->data == MAP_FAILED) {
            c->data = nullptr;
            finishCapture(state, c, false);
            return;
        }
        c->pool   = makeShared<CCWlShmPool>(state.shm->sendCreatePool(c->fd, c->size));
        c->buffer = makeShared<CCWlBuffer>(c->pool->sendCreateBuffer(0, c->w, c->h, c->stride, c->format));
        c->frame->sendCopy(c->buffer->resource());
    });
    c->frame->setReady([&state, c](CCZwlrScreencopyFrameV1*, uint32_t, uint32_t, uint32_t) { finishCapture(state, c, true); });
    c->frame->setFailed([&state, c](CCZwlrScreencopyFrameV1*) { finishCapture(state, c, false); });
}

static void handleStdin(SState& state) {
    char          buf[512];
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

        if (cmd == "exit")
            state.shouldExit = true;
        else if (cmd.starts_with("capture ")) {
            const auto REST = cmd.substr(8);
            const auto SP   = REST.find(' ');
            if (SP != std::string::npos)
                startCapture(state, REST.substr(0, SP), REST.substr(SP + 1));
        }
    }
    state.stdinBuf.erase(0, pos);
}

int main(int argc, char** argv) {
    SState state{};
    state.fractionalMode = argc > 1 && std::string{argv[1]} == "fractional";
    state.display        = wl_display_connect(nullptr);
    if (!state.display) {
        std::println("failed to connect to Wayland display");
        return 1;
    }

    if (!bindGlobals(state) || !setupSurface(state)) {
        std::println("failed to set up test surface");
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

    // process exit tears the connection down
    return 0;
}
