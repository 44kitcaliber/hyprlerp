#include "TitleBar.hpp"
#include "AppColor.hpp"
#include "ClippedPass.hpp"
#include "DecorStyle.hpp"
#include "Hugeicons.hpp"
#include "WindowMath.hpp"

#include "../../../debug/log/Logger.hpp"
#include "../../../desktop/rule/windowRule/WindowRuleApplicator.hpp"
#include "../../../desktop/state/FocusState.hpp"
#include "../../../desktop/view/window/Window.hpp"
#include "../../../desktop/view/window/WindowPresentation.hpp"
#include "../../../sessionLock/SessionLockManager.hpp"
#include "../../../fullscreen/FullscreenController.hpp"
#include "../../../output/Monitor.hpp"
#include "../../../protocols/core/Compositor.hpp"
#include "../../../workspace/HLWorkspace.hpp"
#include "../../Renderer.hpp"
#include "../../pass/RectPassElement.hpp"
#include "../../pass/TexPassElement.hpp"

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <hyprgraphics/image/Image.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <format>
#include <functional>
#include <utility>

using namespace TitleBarDecor;

namespace {
    constexpr auto    IDLE_RESET          = std::chrono::milliseconds(200);
    constexpr auto    SPAM_COOLDOWN       = std::chrono::milliseconds(120);
    constexpr auto    SETTLE_WINDOW       = std::chrono::milliseconds(1500);
    constexpr auto    STAGGER_DELAY       = std::chrono::milliseconds(16);
    constexpr uint8_t FAST_STREAK         = 3;
    constexpr uint8_t NULL_STREAK         = 10;
    constexpr size_t  MAX_TRACKED_COMMITS = 64;

    bool              sameColor(const CHyprColor& a, const CHyprColor& b) {
        constexpr float EPS = 0.004F;
        return std::abs(a.r - b.r) <= EPS && std::abs(a.g - b.g) <= EPS && std::abs(a.b - b.b) <= EPS && std::abs(a.a - b.a) <= EPS;
    }

    struct SCommitTracker {
        std::deque<std::pair<WP<SSurfaceState>, bool>> pending;
        uint64_t                                       lastCommitSerial = 0;
    };

    bool isFocused(const PHLWINDOW& w) {
        return w && Desktop::focusState() && Desktop::focusState()->window() == w;
    }

    CHyprColor withAlpha(CHyprColor color, float a) {
        color.a *= a;
        return color;
    }

    CHyprColor mix(const CHyprColor& from, const CHyprColor& to, float t) {
        return {
            sc<float>(from.r + (to.r - from.r) * t),
            sc<float>(from.g + (to.g - from.g) * t),
            sc<float>(from.b + (to.b - from.b) * t),
            sc<float>(from.a + (to.a - from.a) * t),
        };
    }

    uint32_t quantizeColor(const CHyprColor& color) {
        const uint32_t r = sc<uint32_t>(std::clamp<int>(sc<int>(std::lround(color.r * 1000.0)), 0, 1023));
        const uint32_t g = sc<uint32_t>(std::clamp<int>(sc<int>(std::lround(color.g * 1000.0)), 0, 1023));
        const uint32_t b = sc<uint32_t>(std::clamp<int>(sc<int>(std::lround(color.b * 1000.0)), 0, 1023));
        return r | (g << 10) | (b << 20);
    }

    CBox centeredSquare(const CBox& box, int size) {
        return {std::round(box.middle().x - size * 0.5), std::round(box.middle().y - size * 0.5), sc<double>(size), sc<double>(size)};
    }

    void paintGlassDisc(cairo_t* cr, double cx, double cy, int size, int pad, const CHyprColor& tint, bool active, float scale) {
        const double shadowY = 0.9 * scale;
        const double radius  = std::max(1.0, size / 2.0 - 0.65 * scale);

        auto*        shadow = cairo_pattern_create_radial(cx, cy + shadowY, radius * 0.65, cx, cy + shadowY, radius + pad);
        cairo_pattern_add_color_stop_rgba(shadow, 0, 0, 0, 0, active ? 0.23 : 0.13);
        cairo_pattern_add_color_stop_rgba(shadow, 1, 0, 0, 0, 0);
        cairo_set_source(cr, shadow);
        cairo_arc(cr, cx, cy + shadowY, radius + pad, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_pattern_destroy(shadow);

        cairo_save(cr);
        cairo_arc(cr, cx, cy, radius, 0, 2 * M_PI);
        cairo_clip(cr);
        auto* face = cairo_pattern_create_linear(0, cy - radius, 0, cy + radius);
        cairo_pattern_add_color_stop_rgba(face, 0, std::min(1.0, tint.r * 0.64 + 0.36), std::min(1.0, tint.g * 0.64 + 0.36), std::min(1.0, tint.b * 0.64 + 0.36),
                                          active ? 0.96 : 0.62);
        cairo_pattern_add_color_stop_rgba(face, 0.48, tint.r, tint.g, tint.b, active ? 0.94 : 0.48);
        cairo_pattern_add_color_stop_rgba(face, 1, tint.r * 0.78, tint.g * 0.78, tint.b * 0.78, active ? 0.96 : 0.55);
        cairo_rectangle(cr, cx - radius - 1.0, cy - radius - 1.0, 2.0 * (radius + 1.0), 2.0 * (radius + 1.0));
        cairo_set_source(cr, face);
        cairo_fill(cr);
        cairo_pattern_destroy(face);
        cairo_restore(cr);

        cairo_arc(cr, cx, cy, radius, 0, 2 * M_PI);
        cairo_set_line_width(cr, std::max(0.8 * scale, size * 0.065));
        cairo_set_source_rgba(cr, active ? tint.r * 0.52 : 0.57, active ? tint.g * 0.52 : 0.57, active ? tint.b * 0.52 : 0.60, active ? 0.49 : 0.26);
        cairo_stroke(cr);
    }

    void glassDisc(Render::CRenderContext& ctx, const CBox& box, const CBox& clip, const CHyprColor& tint, bool active, float scale, float alpha) {
        if (alpha <= 0 || !hasState())
            return;
        const int            size     = std::max(1, sc<int>(std::round(Style::button() * scale)));
        const double         shadowY  = 0.9 * scale;
        const int            pad      = std::max(2, sc<int>(std::ceil(std::max(size / 5.0, shadowY + 1.0))));
        const int            dim      = size + 2 * pad;
        bool                 inserted = false;
        const SGlyphCacheKey key{
            .kind   = eGlyphKind::DISC,
            .active = sc<uint8_t>(active ? 1 : 0),
            .size   = sc<uint16_t>(std::clamp(size, 0, 65535)),
            .scaleQ = sc<uint16_t>(std::clamp<int>(sc<int>(std::lround(scale * 100.0)), 0, 65535)),
            .colors = {quantizeColor(tint), 0, 0},
        };
        auto& texture = state().cacheSlot(key, inserted);
        if (inserted) {
            auto* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dim, dim);
            auto* cr      = cairo_create(surface);
            paintGlassDisc(cr, dim / 2.0, dim / 2.0, size, pad, tint, active, scale);
            cairo_surface_flush(surface);
            texture = Render::renderer()->createTexture(surface);
            cairo_destroy(cr);
            cairo_surface_destroy(surface);
        }
        if (!texture)
            return;
        CTexPassElement::SRenderData disc;
        disc.tex     = texture;
        disc.box     = centeredSquare(box, dim);
        disc.clipBox = clip;
        disc.a       = alpha;
        Render::renderer()->addPassElement(ctx, clippedPass(ctx, disc));
    }

    void liquidButtonStrip(Render::CRenderContext& ctx, const CBox& firstSlotBox, const CBox& clip, const CHyprColor& bar, const std::array<CHyprColor, Style::BUTTONS>& buttons,
                           bool active, bool buttonsRight, float scale, float alpha) {
        if (alpha <= 0 || !hasState())
            return;
        const int               size     = std::max(1, sc<int>(std::round(Style::button() * scale)));
        const double            shadowY  = 0.9 * scale;
        const int               pad      = std::max(2, sc<int>(std::ceil(std::max(size / 5.0, shadowY + 1.0))));
        const int               dim      = size + 2 * pad;
        const int               stepPx   = std::max(1, sc<int>(std::round((Style::button() + Style::gap()) * scale)));
        const int               stripW   = dim + (Style::BUTTONS - 1) * stepPx;
        const CHyprColor        inactive = Style::isLight(bar) ? CHyprColor{0.96, 0.96, 0.98, 1} : CHyprColor{0.43, 0.43, 0.46, 1};
        std::array<uint32_t, 3> colors{};
        if (active) {
            for (int i = 0; i < Style::BUTTONS; ++i)
                colors[i] = quantizeColor(buttons[i]);
        } else {
            colors[0] = quantizeColor(inactive);
        }
        bool                 inserted = false;
        const SGlyphCacheKey key{
            .kind   = eGlyphKind::STRIP,
            .button = sc<uint8_t>(buttonsRight ? 1 : 0),
            .active = sc<uint8_t>(active ? 1 : 0),
            .size   = sc<uint16_t>(std::clamp(size, 0, 65535)),
            .glyph  = sc<uint16_t>(std::clamp(stepPx, 0, 65535)),
            .scaleQ = sc<uint16_t>(std::clamp<int>(sc<int>(std::lround(scale * 100.0)), 0, 65535)),
            .colors = colors,
        };
        auto& texture = state().cacheSlot(key, inserted);
        if (inserted) {
            auto* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, stripW, dim);
            auto* cr      = cairo_create(surface);
            for (int i = 0; i < Style::BUTTONS; ++i) {
                const int slot = WindowMath::buttonSlot(i, buttonsRight);
                paintGlassDisc(cr, dim / 2.0 + slot * stepPx, dim / 2.0, size, pad, active ? buttons[i] : inactive, active, scale);
            }
            cairo_surface_flush(surface);
            texture = Render::renderer()->createTexture(surface);
            cairo_destroy(cr);
            cairo_surface_destroy(surface);
        }
        if (!texture)
            return;
        const CBox                   anchor = centeredSquare(firstSlotBox, dim);
        CTexPassElement::SRenderData strip;
        strip.tex     = texture;
        strip.box     = {anchor.x, anchor.y, sc<double>(stripW), sc<double>(dim)};
        strip.clipBox = clip;
        strip.a       = alpha;
        Render::renderer()->addPassElement(ctx, clippedPass(ctx, strip));
    }

    void liquidButton(Render::CRenderContext& ctx, const CBox& box, const CBox& clip, const CHyprColor& bar, const CHyprColor& button, float scale, float alpha, float lit) {
        const CHyprColor inactive = Style::isLight(bar) ? CHyprColor{0.96, 0.96, 0.98, 1} : CHyprColor{0.43, 0.43, 0.46, 1};
        glassDisc(ctx, box, clip, inactive, false, scale, alpha * (1 - lit));
        glassDisc(ctx, box, clip, button, true, scale, alpha * lit);
    }

    void flatButton(Render::CRenderContext& ctx, const CBox& box, const CBox& clip, const CHyprColor& ink, const CHyprColor& button, float scale, float alpha, float lit) {
        const int                   size = std::max(1, sc<int>(std::round(Style::button() * scale)));
        CRectPassElement::SRectData data;
        data.box     = centeredSquare(box, size);
        data.clipBox = clip;
        data.color   = withAlpha(mix(withAlpha(ink, 0.2F), button, lit), alpha);
        data.round   = std::round(size / 2.0);
        Render::renderer()->addPassElement(ctx, clippedPass(ctx, data));
    }

    SP<Render::ITexture> paintTexture(int size, const std::function<void(cairo_t*)>& paint) {
        auto* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
        auto* cr      = cairo_create(surface);
        paint(cr);
        const auto status = cairo_status(cr);
        cairo_surface_flush(surface);
        SP<Render::ITexture> texture;
        if (status == CAIRO_STATUS_SUCCESS)
            texture = Render::renderer()->createTexture(surface);
        else
            LOG(Log::ERR, "[titlebar] Could not paint a title-bar button: {}", cairo_status_to_string(status));
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
        return texture;
    }

    // The compositor's renderText takes the session's font options; this one pins hinting and antialiasing.
    SP<Render::ITexture> titleText(const std::string& text, const CHyprColor& color, int px, const Style::SFont& font, int room, int hinting) {
        auto*                                    context = pango_font_map_create_context(pango_cairo_font_map_get_default());
        auto*                                    options = cairo_font_options_create();
        static constexpr std::array              HINTS   = {CAIRO_HINT_STYLE_NONE, CAIRO_HINT_STYLE_SLIGHT, CAIRO_HINT_STYLE_MEDIUM, CAIRO_HINT_STYLE_FULL};
        cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(options, HINTS[std::clamp(hinting, 0, 3)]);
        cairo_font_options_set_hint_metrics(options, hinting == 0 ? CAIRO_HINT_METRICS_OFF : CAIRO_HINT_METRICS_ON);
        pango_cairo_context_set_font_options(context, options);
        cairo_font_options_destroy(options);
        // Unhinted text keeps fractional advances, as macOS lays it out.
        pango_context_set_round_glyph_positions(context, hinting != 0);
        auto* layout = pango_layout_new(context);
        g_object_unref(context);
        auto* desc = pango_font_description_new();
        pango_font_description_set_family(desc, font.family.c_str());
        pango_font_description_set_absolute_size(desc, px * PANGO_SCALE);
        pango_font_description_set_weight(desc, sc<PangoWeight>(font.weight));
        pango_layout_set_font_description(layout, desc);
        pango_font_description_free(desc);
        pango_layout_set_text(layout, text.c_str(), -1);
        pango_layout_set_width(layout, room * PANGO_SCALE);
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        PangoRectangle ink = {}, logical = {};
        pango_layout_get_pixel_extents(layout, &ink, &logical);
        const int            w = std::max(logical.width, ink.x + ink.width), h = std::max(logical.height, ink.y + ink.height);
        SP<Render::ITexture> texture;
        if (w > 0 && h > 0) {
            auto* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
            auto* cr      = cairo_create(surface);
            cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
            pango_cairo_show_layout(cr, layout);
            cairo_surface_flush(surface);
            if (cairo_status(cr) == CAIRO_STATUS_SUCCESS)
                texture = Render::renderer()->createTexture(surface);
            cairo_destroy(cr);
            cairo_surface_destroy(surface);
        }
        g_object_unref(layout);
        return texture;
    }

    void ringedDisc(Render::CRenderContext& ctx, const CBox& box, const CBox& clip, const CHyprColor& fill, float scale, float alpha) {
        if (alpha <= 0 || !hasState())
            return;
        const int    size = std::max(1, sc<int>(std::round(Style::button() * scale)));
        // AppKit rings each button in a ~0.5 pt darker shade; keep a whole device pixel so it survives 1x.
        const double ring     = std::max(1.0, 0.5 * scale);
        bool         inserted = false;
        const SGlyphCacheKey key{
            .kind   = eGlyphKind::RING,
            .size   = sc<uint16_t>(std::clamp(size, 0, 65535)),
            .scaleQ = sc<uint16_t>(std::clamp<int>(sc<int>(std::lround(ring * 100.0)), 0, 65535)),
            .colors = {quantizeColor(fill), 0, 0},
        };
        auto& texture = state().cacheSlot(key, inserted);
        if (inserted)
            texture = paintTexture(size, [&](cairo_t* cr) {
                const double c    = size / 2.0;
                const auto   edge = mix(fill, CHyprColor{0, 0, 0, sc<float>(fill.a)}, 0.2F);
                cairo_arc(cr, c, c, c, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, edge.r, edge.g, edge.b, edge.a);
                cairo_fill(cr);
                cairo_arc(cr, c, c, c - ring, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, fill.a);
                cairo_fill(cr);
            });
        if (!texture)
            return;
        CTexPassElement::SRenderData disc;
        disc.tex     = texture;
        disc.box     = centeredSquare(box, size);
        disc.clipBox = clip;
        disc.a       = alpha;
        Render::renderer()->addPassElement(ctx, clippedPass(ctx, disc));
    }

    void sequoiaButton(Render::CRenderContext& ctx, const CBox& box, const CBox& clip, const CHyprColor& bar, const CHyprColor& button, float scale, float alpha, float lit) {
        // Unfocused AppKit buttons go flat grey; paint the colour over it so a fade never shows the bar through.
        const CHyprColor idle = Style::isLight(bar) ? CHyprColor{0.867, 0.867, 0.867, 1} : CHyprColor{0.302, 0.302, 0.302, 1};
        if (lit < 1)
            ringedDisc(ctx, box, clip, idle, scale, alpha);
        ringedDisc(ctx, box, clip, button, scale, alpha * lit);
    }

    // Close cross, minimize bar, and the two full-screen corner wedges, in points on a 12 pt button.
    void appKitGlyph(cairo_t* cr, int button, double size) {
        const double u = size / 12.0, c = size / 2.0;
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_width(cr, u);
        switch (button) {
            case 0:
                cairo_move_to(cr, c - 2.2 * u, c - 2.2 * u);
                cairo_line_to(cr, c + 2.2 * u, c + 2.2 * u);
                cairo_move_to(cr, c + 2.2 * u, c - 2.2 * u);
                cairo_line_to(cr, c - 2.2 * u, c + 2.2 * u);
                cairo_stroke(cr);
                break;
            case 1:
                cairo_move_to(cr, c - 2.9 * u, c);
                cairo_line_to(cr, c + 2.9 * u, c);
                cairo_stroke(cr);
                break;
            default:
                for (const double s : {-1.0, 1.0}) {
                    cairo_move_to(cr, c + s * 2.6 * u, c + s * 2.6 * u);
                    cairo_line_to(cr, c + s * 2.6 * u, c - s * 0.9 * u);
                    cairo_line_to(cr, c - s * 0.9 * u, c + s * 2.6 * u);
                    cairo_close_path(cr);
                }
                cairo_fill(cr);
                break;
        }
    }

    SP<Render::ITexture> hugeiconsGlyph(int button, int size, const CHyprColor& color) {
        const int            glyph = std::max(1, sc<int>(std::round(size * Style::glyphScale())));
        const auto           svg   = Hugeicons::windowGlyphs[button];
        Hyprgraphics::CImage image(std::span<const uint8_t>{reinterpret_cast<const uint8_t*>(svg.data()), svg.size()}, Hyprgraphics::IMAGE_FORMAT_SVG, {glyph, glyph});
        const auto           mask = image.cairoSurface();
        if (!image.success() || !mask || mask->status() != CAIRO_STATUS_SUCCESS) {
            LOG(Log::ERR, "[titlebar] Could not draw Hugeicons glyph {}: {}", button, image.getError());
            return nullptr;
        }
        return paintTexture(size, [&](cairo_t* cr) {
            cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
            const double inset = (size - glyph) / 2.0;
            cairo_mask_surface(cr, mask->cairo(), inset, inset);
        });
    }
}

std::chrono::milliseconds CTitleBar::remainingCooldown(std::chrono::steady_clock::time_point now) const {
    const bool throttled = isFocused(m_window.lock()) ? (m_nullStreak >= NULL_STREAK) : (m_unchangedStreak >= FAST_STREAK);
    if (!throttled || m_sampled == std::chrono::steady_clock::time_point{} || (now - m_sampled) >= IDLE_RESET)
        return std::chrono::milliseconds(0);
    const auto since = now - m_sampled;
    if (since >= SPAM_COOLDOWN)
        return std::chrono::milliseconds(0);
    return std::chrono::duration_cast<std::chrono::milliseconds>(SPAM_COOLDOWN - since) + std::chrono::milliseconds(1);
}

void CTitleBar::resample() {
    m_sampleDue = true;
    // Dirty visible bars on commit so the color matches the app on the same frame.
    if (shown() && remainingCooldown(std::chrono::steady_clock::now()).count() == 0)
        damageEntire();
}

void CTitleBar::retry() {
    if (m_sampleDue && shown())
        damageEntire();
}

void CTitleBar::sample(bool opening) {
    if (!m_sampleDue || !hasState())
        return;

    auto&      st  = state();
    const auto now = std::chrono::steady_clock::now();
    if (m_sampled != std::chrono::steady_clock::time_point{} && (now - m_sampled) >= IDLE_RESET) {
        m_unchangedStreak = 0;
        m_nullStreak      = 0;
    }

    if (!opening) {
        const auto wait = remainingCooldown(now);
        if (wait.count() > 0) {
            st.scheduleResample(now, wait);
            return;
        }
    }

    const auto w = m_window.lock();
    if (!isFocused(w) && st.sampledThisFrame) {
        st.scheduleResample(now, STAGGER_DELAY);
        return;
    }

    st.sampledThisFrame = true;
    const auto result   = AppColor::sampleAsync(w);
    if (result.status == AppColor::eSampleStatus::PENDING) {
        // Async PBO transfer is in flight; harvest next frame with zero GPU pipeline stall.
        st.scheduleResample(now, std::chrono::milliseconds(16));
        return;
    }

    m_sampleDue = false;
    m_sampled   = now;
    if (result.color) {
        const bool changed = !m_appColor.has_value() || !sameColor(*result.color, *m_appColor);
        m_unchangedStreak  = changed ? 0 : std::min<uint8_t>(m_unchangedStreak + 1, FAST_STREAK);
        m_nullStreak       = 0;
        m_appColor         = result.color;
    } else {
        m_unchangedStreak = std::min<uint8_t>(m_unchangedStreak + 1, FAST_STREAK);
        m_nullStreak      = std::min<uint8_t>(m_nullStreak + 1, NULL_STREAK);
    }
    if ((now - m_created) < SETTLE_WINDOW || m_commits.empty())
        listen();
}

void CTitleBar::listen() {
    m_commits.clear();
    const auto w    = m_window.lock();
    const auto root = w ? w->resource() : nullptr;
    if (!root)
        return;
    root->breadthfirst(
        [this](SP<CWLSurfaceResource> surface, const Vector2D& offset, void*) {
            auto                         tracker = makeShared<SCommitTracker>();
            const WP<CWLSurfaceResource> surfRef = surface;
            tracker->lastCommitSerial            = surface->commitSerial();

            m_commits.emplace_back(surface->m_events.stateCommit.listen([this, surfRef, offset, tracker](WP<SSurfaceState> state) {
                const auto surface = surfRef.lock();
                if (!state || !surface || state->rejected)
                    return;
                const auto& u = state->updated.bits;
                if (!u.buffer && !u.damage && !u.viewport && !u.scale && !u.transform && !u.offset)
                    return;

                const bool touches = !m_appColor.has_value() || AppColor::commitTouchesTop(m_window.lock(), surface, offset, *state);
                while (!tracker->pending.empty() && !tracker->pending.front().first)
                    tracker->pending.pop_front();
                if (tracker->pending.size() >= MAX_TRACKED_COMMITS)
                    tracker->pending.pop_front();
                tracker->pending.emplace_back(state, touches);
            }));

            m_commits.emplace_back(surface->m_events.commit.listen([this, surfRef, tracker] {
                const auto surface = surfRef.lock();
                if (!surface)
                    return;
                const auto serial = surface->commitSerial();
                if (serial == tracker->lastCommitSerial)
                    return;
                tracker->lastCommitSerial = serial;

                while (!tracker->pending.empty() && !tracker->pending.front().first)
                    tracker->pending.pop_front();
                if (tracker->pending.empty()) {
                    resample();
                    return;
                }

                const bool touches = tracker->pending.front().second;
                tracker->pending.pop_front();
                if (!m_appColor.has_value() || touches)
                    resample();
            }));
        },
        nullptr);
}

void CTitleBar::draw(Render::CRenderContext& ctx, PHLMONITOR monitor, float const& a, const Render::SWindowRenderPresentation& presentation) {
    if (!Style::bars())
        return;
    const auto w = m_window.lock();
    if (w && Fullscreen::controller()->getFullscreenModes(w).internal != Fullscreen::FSMODE_FULLSCREEN)
        paint(ctx, monitor, a, presentation);
}

bool CTitleBar::overFullscreen(PHLMONITOR monitor) const {
    if (!Style::bars() || SessionLock::CSessionLockManager::locked())
        return false;
    const auto w = m_window.lock();
    return validMapped(w) && Fullscreen::controller()->getFullscreenModes(w).internal == Fullscreen::FSMODE_FULLSCREEN && w->m_monitor == monitor && w->m_workspace &&
        w->m_workspace->visible() && (m_reveal->value() > 0 || m_reveal->goal() > 0);
}

void CTitleBar::paint(Render::CRenderContext& ctx, PHLMONITOR monitor, float a, const Render::SWindowRenderPresentation& presentation) {
    const auto w    = m_window.lock();
    const bool away = !above() && m_reveal->value() <= 0;
    if (!validMapped(w) || !decorated())
        return;
    const bool opening = w->presentation().animatingIn();
    sample(opening);

    const auto color = m_appColor.value_or(Style::system());
    if (!(m_color->goal() == color)) {
        if (away || opening || m_appColor.has_value())
            m_color->setValueAndWarp(color);
        else {
            m_color->setConfig(Style::fade());
            *m_color = color;
            damageEntire();
        }
    }

    if (away)
        return;

    const float scale   = monitor->m_scale;
    const float alpha   = a * (above() ? 1.F : m_reveal->value());
    const auto  bar     = barBox();
    const auto  radii   = w->presentation().rounding();
    const float topMax  = std::max(radii.topLeft, radii.topRight);
    const auto  toLocal = [&](CBox box) {
        return box.translate(-monitor->m_position + presentation.floatingOffset + presentation.workspaceOffset - w->presentation().renderPresentation().workspaceOffset)
            .scale(scale)
            .round();
    };
    const auto clip = toLocal(bar);

    // Oversize the rounded rect so its bottom corners stay below the clip; the compositor rounds
    // the client surface against the combined frame so no corner-filler patches are needed below.
    const auto shape = toLocal({bar.x, bar.y, bar.w, Style::height() + 2 * topMax});
    {
        CRectPassElement::SRectData data;
        data.box     = shape;
        data.clipBox = clip;
        data.color   = withAlpha(m_color->value(), alpha);
        data.round   = Math::SCornerRadii{
            std::round(radii.topLeft * scale),
            std::round(radii.topRight * scale),
            0.F,
            0.F,
        };
        data.roundingPower = w->presentation().roundingPower();
        if (above() && data.color.a < 0.999F && w->shouldBlur(presentation)) {
            data.blur                  = true;
            data.blurA                 = alpha;
            data.blurOwner             = w;
            data.workspacePresentation = presentation;
        }
        Render::renderer()->addPassElement(ctx, clippedPass(ctx, data));
    }

    const auto  ink      = Style::inkOn(color);
    const float lit      = std::max(m_focus->value(), m_hover->value());
    bool        anyGlyph = false;
    for (int i = 0; i < Style::BUTTONS; ++i) {
        if (m_glyph[i]->value() > 0.001F) {
            anyGlyph = true;
            break;
        }
    }
    if (Style::buttons() == Style::Buttons::LIQUID && !anyGlyph && (lit <= 0.001F || lit >= 0.999F)) {
        const bool buttonsRight = Style::buttonsRight();
        int        firstBtn     = 0;
        for (int i = 0; i < Style::BUTTONS; ++i) {
            if (WindowMath::buttonSlot(i, buttonsRight) == 0) {
                firstBtn = i;
                break;
            }
        }
        const auto firstSlotBox = toLocal(buttonBox(firstBtn));
        liquidButtonStrip(ctx, firstSlotBox, clip, color, ink.buttons, lit >= 0.999F, buttonsRight, scale, alpha);
    } else {
        for (int i = 0; i < Style::BUTTONS; ++i) {
            const auto box = toLocal(buttonBox(i));
            switch (Style::buttons()) {
                case Style::Buttons::LIQUID: liquidButton(ctx, box, clip, color, ink.buttons[i], scale, alpha, lit); break;
                case Style::Buttons::FLAT: flatButton(ctx, box, clip, ink.text, ink.buttons[i], scale, alpha, lit); break;
                case Style::Buttons::SEQUOIA: sequoiaButton(ctx, box, clip, color, ink.buttons[i], scale, alpha, lit); break;
            }
            if (m_glyph[i]->value() > 0)
                drawGlyph(ctx, i, box, clip, mix(ink.buttons[i], CHyprColor{0, 0, 0, 1}, 0.72F), scale, alpha * m_glyph[i]->value());
        }
    }

    const double margin = Style::titleMargin() > 0 ? Style::titleMargin() : Style::inset() + Style::BUTTONS * (Style::button() + Style::gap());
    const int    room   = sc<int>(std::floor((bar.w - 2 * margin) * scale));
    if (w->metadata().title().empty() || room <= 0)
        return;
    const auto&          titleStr   = w->metadata().title();
    const auto           font       = Style::font();
    const int            hinting    = Style::titleHinting();
    const uint32_t       inkColorQ  = quantizeColor(ink.text);
    const bool           animatingW = w->sizeAnimation() && w->sizeAnimation()->isBeingAnimated();
    const int            renderRoom = animatingW ? std::max(1, (room / 16) * 16) : room;
    SP<Render::ITexture> titleTex;
    for (const auto& entry : m_titleCache) {
        if (!entry.tex || entry.colorQ != inkColorQ || entry.scale != scale || entry.fontPoints != font.points || entry.fontWeight != font.weight ||
            entry.titleHinting != hinting || entry.title != titleStr || entry.fontFamily != font.family)
            continue;
        if (entry.maxWidth == renderRoom || (!entry.truncated && entry.tex->m_size.x <= sc<double>(room))) {
            titleTex = entry.tex;
            break;
        }
    }
    if (!titleTex) {
        const int px = sc<int>(std::round(font.points * scale));
        titleTex     = hinting < 0 ? Render::renderer()->renderText(titleStr, ink.text, px, false, font.family, renderRoom, font.weight) :
                                     titleText(titleStr, ink.text, px, font, renderRoom, hinting);
        if (titleTex) {
            // Leave a conservative margin for Pango word/grapheme ellipsization so a widening window re-renders.
            const double truncMargin       = std::max(24.0, std::round(font.points * scale * 2.0));
            const bool   truncated         = titleTex->m_size.x >= sc<double>(renderRoom) - truncMargin;
            m_titleCache[m_titleCacheNext] = {
                .tex          = titleTex,
                .title        = titleStr,
                .fontFamily   = font.family,
                .scale        = scale,
                .fontPoints   = font.points,
                .fontWeight   = font.weight,
                .titleHinting = hinting,
                .colorQ       = inkColorQ,
                .maxWidth     = renderRoom,
                .truncated    = truncated,
            };
            m_titleCacheNext = (m_titleCacheNext + 1) % m_titleCache.size();
        }
    }
    if (!titleTex)
        return;
    const auto local = toLocal({bar.x, bar.y + Style::titleOffset(), bar.w, Style::height()});
    auto       pos   = local.middle() - titleTex->m_size / 2;
    if (Style::titleAlign() == Style::TitleAlign::LEFT)
        pos.x = local.x + std::round(margin * scale);
    CTexPassElement::SRenderData title;
    title.tex     = titleTex;
    title.box     = CBox{pos, titleTex->m_size}.round();
    title.clipBox = clip;
    title.a       = alpha * (0.5F + 0.5F * m_focus->value());
    Render::renderer()->addPassElement(ctx, clippedPass(ctx, title));
}

void CTitleBar::drawGlyph(Render::CRenderContext& ctx, int button, const CBox& box, const CBox& clip, const CHyprColor& color, float scale, float alpha) {
    if (!hasState())
        return;
    const int            size     = std::max(1, sc<int>(std::round(Style::button() * scale)));
    const bool           appKit   = Style::buttons() == Style::Buttons::SEQUOIA;
    const int            glyph    = appKit ? 0 : std::max(1, sc<int>(std::round(size * Style::glyphScale())));
    bool                 inserted = false;
    const SGlyphCacheKey key{
        .kind   = appKit ? eGlyphKind::APPKIT_GLYPH : eGlyphKind::GLYPH,
        .button = sc<uint8_t>(std::clamp(button, 0, 255)),
        .size   = sc<uint16_t>(std::clamp(size, 0, 65535)),
        .glyph  = sc<uint16_t>(std::clamp(glyph, 0, 65535)),
        .colors = {quantizeColor(color), 0, 0},
    };
    auto& tex = state().cacheSlot(key, inserted);
    if (inserted) {
        if (appKit)
            tex = paintTexture(size, [&](cairo_t* cr) {
                cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
                appKitGlyph(cr, button, size);
            });
        else
            tex = hugeiconsGlyph(button, size, color);
    }
    if (!tex)
        return;
    CTexPassElement::SRenderData data;
    data.tex     = tex;
    data.box     = centeredSquare(box, size);
    data.clipBox = clip;
    data.a       = alpha;
    Render::renderer()->addPassElement(ctx, clippedPass(ctx, data));
}
