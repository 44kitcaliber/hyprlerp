// test client for interactive resize pacing: usage: xdg-slow-resize <log-file> [<rrggbb> [<app-id> [ssd|margin]]]
// logs configure/commit times; stdin commands: delay, color, maximize, unmaximize, refuse, normal, chromium, capture, exit

#include <algorithm>
#include <chrono>
#include <deque>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <map>
#include <format>
#include <poll.h>
#include <print>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#include <wayland-client.h>
#include <wayland.hpp>
#include <wlr-screencopy-unstable-v1.hpp>
#include <xdg-shell.hpp>
#include <xdg-decoration-unstable-v1.hpp>
#include <viewporter.hpp>

#include <hyprutils/memory/Casts.hpp>
#include <hyprutils/memory/SharedPtr.hpp>

using namespace Hyprutils::Memory;

static constexpr int DEFAULT_W = 320;
static constexpr int DEFAULT_H = 240;

struct SPendingConfigure {
    uint32_t                              serial = 0;
    int                                   w = 0, h = 0;
    std::chrono::steady_clock::time_point due;
};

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
    CSharedPointer<CCZwlrScreencopyManagerV1>         screencopy;
    std::map<std::string, CSharedPointer<CCWlOutput>> outputs;
    std::vector<CSharedPointer<CCWlOutput>>           pendingOutputs;
    std::vector<SCapture*>                            captures;
    uint32_t                                          color = 0xFF000000;
    std::string                                       appId = "xdg-slow-resize";
    CSharedPointer<CCWlRegistry>                      registry;
    CSharedPointer<CCWlCompositor>                    compositor;
    CSharedPointer<CCWlShm>                           shm;
    CSharedPointer<CCXdgWmBase>                       xdgWm;
    CSharedPointer<CCWpViewporter>                    viewporter;
    CSharedPointer<CCWpViewport>                      viewport;
    bool                                              chromium  = false;
    int                                               chromBufW = 0, chromBufH = 0; // chromium mode: the one buffer's size

    CSharedPointer<CCWlShmPool>                       shmPool;
    CSharedPointer<CCWlBuffer>                        shmBuffer;
    int                                               shmFD   = -1;
    bool                                              hasXRGB = false;

    CSharedPointer<CCZxdgDecorationManagerV1>         decoManager;
    CSharedPointer<CCZxdgToplevelDecorationV1>        decoration;
    bool                                              wantSSD    = false;
    bool                                              wantMargin = false;

    CSharedPointer<CCWlSurface>                       surface;
    CSharedPointer<CCXdgSurface>                      xdgSurface;
    CSharedPointer<CCXdgToplevel>                     toplevel;

    std::string                                       logPath;
    std::FILE*                                        log = nullptr;
    std::string                                       stdinBuf;
    std::chrono::steady_clock::time_point             start   = std::chrono::steady_clock::now();
    int                                               delayMs = 0;
    bool                                              refuse  = false;
    bool                                              recolor = false;                    // the next answer allocates a fresh buffer in state.color
    int                                               nextW = 0, nextH = 0;               // size of the configure being handled
    int                                               curW = DEFAULT_W, curH = DEFAULT_H; // size of the committed buffer
    std::deque<SPendingConfigure>                     pending;
    bool                                              shouldExit = false;
};

static long nowMs(const SState& state) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - state.start).count();
}

static void logLine(SState& state, const char* kind, int w, int h) {
    if (!state.log)
        return;
    std::fprintf(state.log, "%s %d %d %ld\n", kind, w, h, nowMs(state));
    std::fflush(state.log);
}

static void writeStatus(const std::string& file, bool ok) {
    if (auto* f = std::fopen((file + ".status").c_str(), "w")) {
        std::fprintf(f, "%s\n", ok ? "done" : "failed");
        std::fclose(f);
    }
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
        } else if (INTERFACE == "wp_viewporter")
            state.viewporter = makeShared<CCWpViewporter>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &wp_viewporter_interface, 1)));
        else if (INTERFACE == "xdg_wm_base")
            state.xdgWm = makeShared<CCXdgWmBase>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &xdg_wm_base_interface, std::min(version, 6U))));
        else if (INTERFACE == "zxdg_decoration_manager_v1")
            state.decoManager = makeShared<CCZxdgDecorationManagerV1>(
                rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &zxdg_decoration_manager_v1_interface, std::min(version, 2U))));
        else if (INTERFACE == "zwlr_screencopy_manager_v1")
            state.screencopy = makeShared<CCZwlrScreencopyManagerV1>(
                rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(registry->resource()), id, &zwlr_screencopy_manager_v1_interface, std::min(version, 3U))));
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

    // the binds above answer with events (wl_shm.format) only after the first roundtrip has already returned
    wl_display_roundtrip(state.display);
    wl_display_roundtrip(state.display);
    return state.compositor && state.shm && state.xdgWm && state.hasXRGB && state.screencopy && !state.outputs.empty();
}

static bool createBuffer(SState& state, int w, int h) {
    constexpr int MARGIN = 20;
    const int     bufW   = w + (state.wantMargin ? 2 * MARGIN : 0);
    const int     bufH   = h + (state.wantMargin ? 2 * MARGIN : 0);
    const size_t  STRIDE = bufW * 4;
    const size_t  SIZE   = bufH * STRIDE;

    state.shmBuffer.reset();
    state.shmPool.reset();
    if (state.shmFD >= 0)
        close(state.shmFD);

    const std::string NAME = std::format("/wl-shm-xdg-slow-resize-{}", getpid());
    state.shmFD            = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (state.shmFD < 0)
        return false;

    if (shm_unlink(NAME.c_str()) < 0 || ftruncate(state.shmFD, SIZE) < 0)
        return false;

    void* data = mmap(nullptr, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, state.shmFD, 0);
    if (data == MAP_FAILED)
        return false;
    auto* px = sc<uint32_t*>(data);
    for (int y = 0; y < bufH; ++y)
        for (int x = 0; x < bufW; ++x)
            px[y * bufW + x] = state.wantMargin && (x < MARGIN || y < MARGIN || x >= bufW - MARGIN || y >= bufH - MARGIN) ? 0xFFFF0000 : state.color;
    munmap(data, SIZE);

    state.shmPool   = makeShared<CCWlShmPool>(state.shm->sendCreatePool(state.shmFD, SIZE));
    state.shmBuffer = makeShared<CCWlBuffer>(state.shmPool->sendCreateBuffer(0, bufW, bufH, STRIDE, WL_SHM_FORMAT_XRGB8888));
    state.curW      = w;
    state.curH      = h;
    return state.shmBuffer && state.shmBuffer->resource();
}

// Chromium/Electron: a single buffer at the largest size seen, transparent padding, the used w*h drawn top-left, cropped by set_source
static void answerChromium(SState& state, uint32_t serial, int w, int h) {
    const bool GROW = !state.shmBuffer || w > state.chromBufW || h > state.chromBufH;
    if (GROW) {
        const int    BW     = std::max(w, state.chromBufW);
        const int    BH     = std::max(h, state.chromBufH);
        const size_t STRIDE = BW * 4;
        const size_t SIZE   = BH * STRIDE;
        state.shmBuffer.reset();
        state.shmPool.reset();
        if (state.shmFD >= 0)
            close(state.shmFD);
        const std::string NAME = std::format("/wl-shm-xdg-slow-resize-{}", getpid());
        state.shmFD            = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
        if (state.shmFD < 0 || shm_unlink(NAME.c_str()) < 0 || ftruncate(state.shmFD, SIZE) < 0) {
            state.shouldExit = true;
            return;
        }
        state.shmPool   = makeShared<CCWlShmPool>(state.shm->sendCreatePool(state.shmFD, SIZE));
        state.shmBuffer = makeShared<CCWlBuffer>(state.shmPool->sendCreateBuffer(0, BW, BH, STRIDE, WL_SHM_FORMAT_ARGB8888));
        state.chromBufW = BW;
        state.chromBufH = BH;
    }

    // repaint: transparent everywhere, the colour only inside the used region
    const size_t SIZE = sc<size_t>(state.chromBufW) * state.chromBufH * 4;
    void*        data = mmap(nullptr, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, state.shmFD, 0);
    if (data == MAP_FAILED) {
        state.shouldExit = true;
        return;
    }
    auto* px = sc<uint32_t*>(data);
    for (int y = 0; y < state.chromBufH; ++y)
        for (int x = 0; x < state.chromBufW; ++x)
            px[y * state.chromBufW + x] = x < w && y < h ? state.color : 0x00000000;
    munmap(data, SIZE);
    state.recolor = false;
    state.curW    = w;
    state.curH    = h;

    state.xdgSurface->sendAckConfigure(serial);
    state.viewport->sendSetSource(wl_fixed_from_int(0), wl_fixed_from_int(0), wl_fixed_from_int(w), wl_fixed_from_int(h));
    state.surface->sendAttach(state.shmBuffer.get(), 0, 0);
    state.surface->sendDamageBuffer(0, 0, state.chromBufW, state.chromBufH);
    state.surface->sendCommit();
    logLine(state, "commit", w, h);
}

// acks the configure and commits a buffer of the size it asked for (or the old size when refusing)
static void answer(SState& state, uint32_t serial, int w, int h) {
    if (w <= 0 || h <= 0) {
        w = state.curW;
        h = state.curH;
    }
    if (state.refuse)
        w = state.curW, h = state.curH;

    if (state.chromium && state.viewport) {
        answerChromium(state, serial, w, h);
        return;
    }

    if (!state.shmBuffer || w != state.curW || h != state.curH || state.recolor) {
        state.recolor = false;
        if (!createBuffer(state, w, h)) {
            state.shouldExit = true;
            return;
        }
    }

    state.xdgSurface->sendAckConfigure(serial);
    if (state.wantMargin)
        state.xdgSurface->sendSetWindowGeometry(20, 20, w, h);
    state.surface->sendAttach(state.shmBuffer.get(), 0, 0);
    state.surface->sendDamageBuffer(0, 0, w + (state.wantMargin ? 40 : 0), h + (state.wantMargin ? 40 : 0));
    state.surface->sendCommit();
    logLine(state, "commit", w, h);
}

static bool setupSurface(SState& state) {
    state.xdgWm->setPing([&state](CCXdgWmBase*, uint32_t serial) { state.xdgWm->sendPong(serial); });

    state.surface    = makeShared<CCWlSurface>(state.compositor->sendCreateSurface());
    state.xdgSurface = makeShared<CCXdgSurface>(state.xdgWm->sendGetXdgSurface(state.surface->resource()));
    state.toplevel   = makeShared<CCXdgToplevel>(state.xdgSurface->sendGetToplevel());
    if (!state.surface->resource() || !state.xdgSurface->resource() || !state.toplevel->resource())
        return false;

    if (state.viewporter)
        state.viewport = makeShared<CCWpViewport>(state.viewporter->sendGetViewport(state.surface->resource()));

    state.toplevel->setClose([&state](CCXdgToplevel*) { state.shouldExit = true; });
    state.toplevel->setConfigure([&state](CCXdgToplevel*, int32_t w, int32_t h, wl_array*) {
        state.nextW = w;
        state.nextH = h;
        logLine(state, "configure", w, h);
    });

    state.xdgSurface->setConfigure([&state](CCXdgSurface*, uint32_t serial) {
        const bool FIRST = !state.shmBuffer;
        if (state.delayMs > 0 && !FIRST) {
            state.pending.push_back({serial, state.nextW, state.nextH, std::chrono::steady_clock::now() + std::chrono::milliseconds(state.delayMs)});
            return;
        }
        answer(state, serial, state.nextW, state.nextH);
    });

    if (state.wantSSD) {
        if (!state.decoManager)
            return false;
        state.decoration = makeShared<CCZxdgToplevelDecorationV1>(state.decoManager->sendGetToplevelDecoration(state.toplevel->resource()));
        if (!state.decoration->resource())
            return false;
        state.decoration->setConfigure([](CCZxdgToplevelDecorationV1*, zxdgToplevelDecorationV1Mode) {});
        state.decoration->sendSetMode(ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }

    state.toplevel->sendSetTitle("XDG states test client");
    state.toplevel->sendSetAppId(state.appId.c_str());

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
        const std::string NAME = std::format("/wl-shm-xdg-slow-resize-cap-{}", getpid());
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

        if (cmd.starts_with("delay ")) {
            state.delayMs = std::atoi(cmd.c_str() + 6);
            state.refuse  = false;
        } else if (cmd.starts_with("color ")) {
            state.color   = 0xFF000000 | sc<uint32_t>(std::strtoul(cmd.c_str() + 6, nullptr, 16));
            state.recolor = true;
        } else if (cmd == "chromium") {
            state.chromium = true;
            state.delayMs  = 0;
            state.refuse   = false;
        } else if (cmd == "maximize") {
            state.toplevel->sendSetMaximized();
        } else if (cmd == "unmaximize") {
            state.toplevel->sendUnsetMaximized();
        } else if (cmd == "refuse") {
            state.delayMs = 0;
            state.refuse  = true;
        } else if (cmd == "normal") {
            state.delayMs = 0;
            state.refuse  = false;
        } else if (cmd.starts_with("capture ")) {
            const auto REST = cmd.substr(8);
            const auto SP   = REST.find(' ');
            if (SP != std::string::npos)
                startCapture(state, REST.substr(0, SP), REST.substr(SP + 1));
        } else if (cmd == "exit")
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
    state.viewport.reset();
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
    if (argc < 2 || argc > 5) {
        std::println("usage: xdg-slow-resize <state-log-file> [<rrggbb> [<app-id> [ssd|margin]]]");
        return 1;
    }

    SState state{};
    state.logPath = argv[1];
    if (argc >= 3)
        state.color = 0xFF000000 | sc<uint32_t>(std::strtoul(argv[2], nullptr, 16));
    if (argc >= 4)
        state.appId = argv[3];
    state.wantSSD    = argc >= 5 && std::string(argv[4]) == "ssd";
    state.wantMargin = argc >= 5 && std::string(argv[4]) == "margin";
    state.log        = std::fopen(state.logPath.c_str(), "w");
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
        int timeout = -1;
        if (!state.pending.empty()) {
            const auto LEFT = std::chrono::duration_cast<std::chrono::milliseconds>(state.pending.front().due - std::chrono::steady_clock::now()).count();
            timeout         = LEFT > 0 ? sc<int>(LEFT) : 0;
        }
        const int ret = poll(fds, 2, timeout);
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

        while (!state.pending.empty() && state.pending.front().due <= std::chrono::steady_clock::now()) {
            const auto P = state.pending.front();
            state.pending.pop_front();
            answer(state, P.serial, P.w, P.h);
        }
        wl_display_flush(state.display);
    }

    disconnect(state);
    return 0;
}
