#include "Genie.hpp"

#include "../../../animation/AnimationManager.hpp"
#include "../../../debug/log/Logger.hpp"
#include "../../../desktop/rule/windowRule/WindowRuleApplicator.hpp"
#include "../../../desktop/view/window/Window.hpp"
#include "../../../helpers/math/Math.hpp"
#include "../../../output/Monitor.hpp"
#include "../../OpenGL.hpp"
#include "../../Renderer.hpp"

#include <hyprutils/animation/BezierCurve.hpp>

#include <algorithm>
#include <array>
#include <cmath>

using namespace TitleBarDecor;

namespace {
    double smoothstep(double from, double to, double value) {
        const double t = std::clamp((value - from) / (to - from), 0.0, 1.0);
        return t * t * (3 - 2 * t);
    }

    Vector2D deformPoint(const CBox& source, const CBox& frame, const CBox& target, double progress, double u, double v) {
        const double NECK   = smoothstep(0, 0.4, progress);
        const double FALL   = smoothstep(0.35, 1, progress);
        const double END    = target.y + target.h / 2;
        const double TOP    = std::lerp(frame.y, END, FALL);
        const double BOTTOM = std::lerp(frame.y + frame.h, END, NECK);
        const double X = source.x + source.w * u, Y = source.y + source.h * v;
        const double V     = (Y - frame.y) / frame.h;
        const double PULL  = FALL + (1 - FALL) * NECK * smoothstep(0, 1, V);
        const double LEFT  = std::lerp(frame.x, target.x, PULL);
        const double RIGHT = std::lerp(frame.x + frame.w, target.x + target.w, PULL);
        // Deform relative to the window frame so shadow padding does not delay the neck.
        return {std::lerp(LEFT, RIGHT, (X - frame.x) / frame.w), std::lerp(TOP, BOTTOM, V)};
    }

    CBox poseBounds(const CBox& source, const CBox& frame, const CBox& target, double progress) {
        const Vector2D P00   = deformPoint(source, frame, target, progress, 0, 0);
        const Vector2D P10   = deformPoint(source, frame, target, progress, 1, 0);
        const Vector2D P01   = deformPoint(source, frame, target, progress, 0, 1);
        const Vector2D P11   = deformPoint(source, frame, target, progress, 1, 1);
        const double   MIN_X = std::min({P00.x, P10.x, P01.x, P11.x});
        const double   MAX_X = std::max({P00.x, P10.x, P01.x, P11.x});
        const double   MIN_Y = std::min({P00.y, P10.y, P01.y, P11.y});
        const double   MAX_Y = std::max({P00.y, P10.y, P01.y, P11.y});
        return {MIN_X, MIN_Y, MAX_X - MIN_X, MAX_Y - MIN_Y};
    }

    double maxCornerTravelPx(const CBox& source, const CBox& frame, const CBox& target, double a, double b, double scale) {
        double best = 0;
        for (double u : {0.0, 1.0}) {
            for (double v : {0.0, 1.0}) {
                const Vector2D D = (deformPoint(source, frame, target, a, u, v) - deformPoint(source, frame, target, b, u, v)) * scale;
                best             = std::max(best, std::hypot(D.x, D.y));
            }
        }
        return best;
    }

    void appendMesh(std::vector<SMeshRenderVertex>& out, const CBox& source, const CBox& frame, const CBox& target, const Vector2D& output, double progress) {
        constexpr int                COLS   = 24;
        constexpr int                STRIPS = 32;
        const double                 NECK   = smoothstep(0, 0.4, progress);
        const double                 FALL   = smoothstep(0.35, 1, progress);
        const double                 END    = target.y + target.h / 2;
        const double                 TOP    = std::lerp(frame.y, END, FALL);
        const double                 BOTTOM = std::lerp(frame.y + frame.h, END, NECK);
        const double                 INV_OX = 1.0 / output.x;
        const double                 INV_OY = 1.0 / output.y;

        std::array<double, COLS + 1> colT{}, colU{};
        for (int c = 0; c <= COLS; ++c) {
            const double X = source.x + source.w * (sc<double>(c) / COLS);
            colT[c]        = (X - frame.x) / frame.w;
            colU[c]        = X * INV_OX;
        }

        struct SRow {
            double left, right, yPos, vUv;
        };
        std::array<SRow, STRIPS + 1> rows{};
        for (int r = 0; r <= STRIPS; ++r) {
            const double Y    = source.y + source.h * (sc<double>(r) / STRIPS);
            const double V    = (Y - frame.y) / frame.h;
            const double PULL = FALL + (1 - FALL) * NECK * smoothstep(0, 1, V);
            rows[r]           = {
                .left  = std::lerp(frame.x, target.x, PULL),
                .right = std::lerp(frame.x + frame.w, target.x + target.w, PULL),
                .yPos  = std::lerp(TOP, BOTTOM, V) * INV_OY,
                .vUv   = Y * INV_OY,
            };
        }

        const auto vertex = [&](int c, int r) -> SMeshRenderVertex {
            const auto& ROW = rows[r];
            return {sc<float>(std::lerp(ROW.left, ROW.right, colT[c]) * INV_OX), sc<float>(ROW.yPos), sc<float>(colU[c]), sc<float>(ROW.vUv)};
        };

        out.reserve(out.size() + sc<size_t>(COLS) * STRIPS * 6);
        for (int r = 0; r < STRIPS; ++r) {
            for (int c = 0; c < COLS; ++c) {
                const auto P00 = vertex(c, r);
                const auto P01 = vertex(c, r + 1);
                const auto P10 = vertex(c + 1, r);
                const auto P11 = vertex(c + 1, r + 1);
                if (((r + c) & 1) == 0) {
                    out.push_back(P00);
                    out.push_back(P01);
                    out.push_back(P10);
                    out.push_back(P10);
                    out.push_back(P01);
                    out.push_back(P11);
                } else {
                    out.push_back(P00);
                    out.push_back(P01);
                    out.push_back(P11);
                    out.push_back(P00);
                    out.push_back(P11);
                    out.push_back(P10);
                }
            }
        }
    }

    class CGeniePass : public IPassElement {
      public:
        CGeniePass(SP<Render::IFramebuffer> snapshot, const CBox& source, const CBox& frame, const CBox& target, const Vector2D& output, float progress,
                   const Render::GL::CHyprOpenGLImpl::STextureRenderData::SGenieBlurData& genieBlur, bool privateContent) :
            m_snapshot(snapshot), m_genieBlur(genieBlur), m_private(privateContent) {
            appendMesh(m_vertices, source, frame, target, output, progress);
            m_bounds = poseBounds(source, frame, target, progress).intersection({0, 0, output.x, output.y});
        }

        std::vector<UP<IPassElement>> draw(Render::CRenderContext& ctx) override {
            const auto GL      = Render::renderer()->glBackend();
            const auto MONITOR = ctx.m_data.pMonitor.lock();
            if (!GL || !MONITOR || m_bounds.empty() || m_vertices.empty() || !ctx.shouldRenderContent(m_private))
                return {};
            const CBox BOX{0, 0, MONITOR->m_transformedSize.x, MONITOR->m_transformedSize.y};
            const CBox PHYS_BOUNDS     = m_bounds.copy().scale(MONITOR->m_scale).expand(4).round().intersection(BOX);
            CRegion    compositeDamage = ctx.m_data.damage.copy();
            compositeDamage.intersect(PHYS_BOUNDS);
            if (compositeDamage.empty())
                return {};

            GL->renderTextureMesh(ctx, m_snapshot->getTexture(), BOX, m_vertices, {.damage = &compositeDamage, .allowDim = false, .genieBlur = m_genieBlur});
            return {};
        }

        bool needsLiveBlur(Render::CRenderContext&) override {
            return false;
        }
        bool needsPrecomputeBlur(Render::CRenderContext&) override {
            return false;
        }
        const char* passName() override {
            return "CGeniePass";
        }
        ePassElementType type() override {
            return EK_CUSTOM;
        }
        std::optional<CBox> boundingBox(Render::CRenderContext&) override {
            return m_bounds;
        }

      private:
        SP<Render::IFramebuffer>                                        m_snapshot;
        CBox                                                            m_bounds;
        std::vector<SMeshRenderVertex>                                  m_vertices;
        Render::GL::CHyprOpenGLImpl::STextureRenderData::SGenieBlurData m_genieBlur;
        bool                                                            m_private;
    };
}

UP<CGenie> CGenie::capture(PHLWINDOW window, const CBox& target, float from, SP<Render::IFramebuffer> provided) {
    const auto  MONITOR = window ? window->m_monitor.lock() : nullptr;
    const char* WHY     = !MONITOR                          ? "window has no monitor" :
        !Style::motionEnabled()                             ? "window motion is off" :
        !Render::renderer()->glBackend()                       ? "no GL backend" :
        window->m_ruleApplicator->noAnim().valueOrDefault() ? "noanim rule" :
                                                              nullptr;
    if (WHY) {
        LOG(Log::DEBUG, "[titlebar] genie capture refused: {}", WHY);
        return nullptr;
    }
    const auto BOX = target.intersection({0, 0, MONITOR->m_size.x, MONITOR->m_size.y});
    if (BOX.empty()) {
        LOG(Log::DEBUG, "[titlebar] genie capture refused: target box {}x{}+{}+{} is outside the monitor", target.w, target.h, target.x, target.y);
        return nullptr;
    }
    const auto SNAPSHOT = provided ? provided : Render::renderer()->makeSnapshotFB(window);
    if (!SNAPSHOT || !SNAPSHOT->isAllocated()) {
        LOG(Log::DEBUG, "[titlebar] genie capture refused: snapshot not allocated");
        return nullptr;
    }
    auto effect = UP<CGenie>(new CGenie(window, BOX, SNAPSHOT, from));
    if (effect->m_source.empty() || effect->m_frame.empty()) {
        LOG(Log::DEBUG, "[titlebar] genie capture refused: empty {} (source {}x{}, frame {}x{})", effect->m_source.empty() ? "source" : "frame", effect->m_source.w,
            effect->m_source.h, effect->m_frame.w, effect->m_frame.h);
        return nullptr;
    }
    return effect;
}

CGenie::CGenie(PHLWINDOW window, const CBox& target, SP<Render::IFramebuffer> snapshot, float from) :
    m_window(window), m_monitor(window->m_monitor), m_workspace(window->m_workspace), m_target(target),
    m_windowBox(window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT)), m_snapshot(snapshot), m_private(window->m_ruleApplicator->noScreenShare().valueOrDefault()) {
    const auto MONITOR = monitor();
    m_source           = window->getFullWindowBoundingBox().translate(-MONITOR->m_position).intersection({0, 0, MONITOR->m_size.x, MONITOR->m_size.y});
    m_frame            = window->getWindowBoxUnified(Desktop::View::RESERVED_EXTENTS).translate(-MONITOR->m_position);
    Animation::mgr()->createAnimation(from, m_progress, Style::minimize(), AVARDAMAGE_NONE);
    m_progress->setUpdateCallback([this](auto) { damage(); });
}

CGenie::~CGenie() {
    if (m_progress)
        m_progress->resetAllCallbacks();
    damage();
}

void CGenie::toward(bool minimized) {
    const float GOAL = minimized ? 1.F : 0.F;
    m_from           = m_progress->value();
    if (std::abs(m_from - GOAL) < 0.001F) {
        m_progress->setValueAndWarp(GOAL);
        damage();
        return;
    }
    m_config          = makeShared<Style::Config>(*Style::minimize());
    m_config->pValues = m_config;
    m_config->internalSpeed *= std::abs(GOAL - m_from);
    m_config->internalSpeed = std::max(0.1F, m_config->internalSpeed);
    m_progress->setConfig(m_config);
    *m_progress = GOAL;
    damage();
}

void CGenie::paint(Render::CRenderContext& ctx) const {
    const auto MONITOR = monitor();
    if (!MONITOR)
        return;
    const auto                                                      W       = m_window.lock();
    const float                                                     CURRENT = m_progress->value();

    Render::GL::CHyprOpenGLImpl::STextureRenderData::SGenieBlurData genieBlur;
    if (m_config && Style::minimizeExposure() > 0 && MONITOR->m_size.x > 0.0 && MONITOR->m_size.y > 0.0) {
        const auto  CURVE   = Animation::mgr()->getBezier(m_progress->getBezierName());
        const float DUR_MS  = std::max(1.F, m_config->internalSpeed * 100.F);
        const float PHASE   = std::clamp(m_progress->getPercent() + Animation::mgr()->lastLeadMs() / DUR_MS, 0.F, 1.F);
        const float SHUTTER = sc<float>(Style::minimizeExposure()) / DUR_MS;
        const float LO = std::min(m_from, CURRENT), HI = std::max(m_from, CURRENT);
        const auto  sampleAt = [&](float t) {
            const float CLAMPED = std::clamp(t, 0.F, 1.F);
            const float VALUE   = std::lerp(m_from, m_progress->goal(), CURVE ? CURVE->getYForPoint(CLAMPED) : CLAMPED);
            return std::clamp(VALUE, LO, HI);
        };
        const float  EARLIEST = sampleAt(PHASE - SHUTTER);
        const double TRAIL_PX = maxCornerTravelPx(m_source, m_frame, m_target, CURRENT, EARLIEST, MONITOR->m_scale);
        if (TRAIL_PX >= 2.0) {
            const Vector2D OUT    = MONITOR->m_size;
            const auto     topCur = deformPoint(m_source, m_frame, m_target, CURRENT, 0.5, 0.0);
            const auto     botCur = deformPoint(m_source, m_frame, m_target, CURRENT, 0.5, 1.0);
            const auto     topEar = deformPoint(m_source, m_frame, m_target, EARLIEST, 0.5, 0.0);
            const auto     botEar = deformPoint(m_source, m_frame, m_target, EARLIEST, 0.5, 1.0);

            const double   curH   = std::max(1.0, std::abs(botCur.y - topCur.y));
            const double   scaleY = m_source.h / curH;
            const double   maxY   = 22.0 / OUT.y;
            const double   maxX   = 16.0 / OUT.x;
            const double   velTop = std::clamp((topCur.y - topEar.y) * scaleY / OUT.y, -maxY, maxY);
            const double   velBot = std::clamp((botCur.y - botEar.y) * scaleY / OUT.y, -maxY, maxY);
            const double   velX   = std::clamp((botCur.x - botEar.x) / OUT.x, -maxX, maxX);

            genieBlur.enabled = true;
            genieBlur.uvRect  = {m_source.x / OUT.x, m_source.y / OUT.y, m_source.w / OUT.x, m_source.h / OUT.y};
            genieBlur.velY    = {velTop, velBot};
            genieBlur.velX    = sc<float>(velX);
        }
    }
    Render::IHyprRenderer::addPassElement(ctx,
                                          makeUnique<CGeniePass>(m_snapshot, m_source, m_frame, m_target, MONITOR->m_size, CURRENT, genieBlur,
                                                                 m_private || (W && W->m_ruleApplicator->noScreenShare().valueOrDefault())));
}

CBox CGenie::currentBounds() const {
    const auto MONITOR = monitor();
    if (!MONITOR || !m_progress)
        return {};
    const float CURRENT = m_progress->value();
    return poseBounds(m_source, m_frame, m_target, CURRENT).intersection({0, 0, MONITOR->m_size.x, MONITOR->m_size.y});
}

bool CGenie::finished() const {
    return !m_progress || !m_progress->isBeingAnimated() || std::abs(m_progress->value() - m_progress->goal()) < 0.001F;
}

void CGenie::close() {
    if (const auto W = m_window.lock())
        m_private |= W->m_ruleApplicator->noScreenShare().valueOrDefault();
    m_closing = true;
    m_window.reset();
    toward(true);
}

bool CGenie::valid() const {
    const auto W         = m_window.lock();
    const auto WORKSPACE = m_workspace.lock();
    return (m_closing || validMapped(W)) && monitor() && WORKSPACE && WORKSPACE->visible();
}

bool CGenie::sameDestination(PHLWINDOW window) const {
    return window->m_monitor == m_monitor && window->m_workspace == m_workspace && window->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL) == m_windowBox;
}

PHLMONITOR CGenie::monitor() const {
    return m_monitor.lock();
}

void CGenie::damage() {
    const auto M = monitor();
    if (!M)
        return;
    const CBox MON_PHYS{0, 0, M->m_transformedSize.x, M->m_transformedSize.y};
    const CBox CUR = currentBounds().scale(M->m_scale).expand(6).round().intersection(MON_PHYS);
    if (!m_lastDamaged.empty())
        M->addDamage(m_lastDamaged);
    if (!CUR.empty())
        M->addDamage(CUR);
    m_lastDamaged = CUR;
}

void CGenie::clearPass() {
    if (!Render::renderer())
        return;
    auto& ctx = Render::renderer()->context();
    ctx.m_pass.removeAllOfType("CGeniePass");
    if (ctx.m_currentPass && ctx.m_currentPass != &ctx.m_pass)
        ctx.m_currentPass->removeAllOfType("CGeniePass");
}
