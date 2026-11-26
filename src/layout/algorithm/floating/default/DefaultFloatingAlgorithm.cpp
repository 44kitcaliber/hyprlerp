#include "DefaultFloatingAlgorithm.hpp"

#include "../../Algorithm.hpp"

#include "../../../target/WindowTarget.hpp"
#include "../../../space/Space.hpp"

#include "../../../../config/ConfigValue.hpp"
#include "../../../../Compositor.hpp"
#include "../../../../desktop/rule/windowRule/WindowRuleApplicator.hpp"
#include "../../../../desktop/state/WindowState.hpp"
#include "../../../../desktop/view/window/Window.hpp"
#include "../../../../event/EventBus.hpp"
#include "../../../../managers/eventLoop/EventLoopManager.hpp"
#include "../../../../managers/eventLoop/EventLoopTimer.hpp"
#include "../../../../managers/fullscreen/FullscreenController.hpp"
#include "../../../../managers/fullscreen/handler/FullscreenHandler.hpp"
#include "../../../../output/Monitor.hpp"
#include "../../../../state/MonitorState.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <unistd.h>
#include <unordered_map>
#include <vector>

using namespace Layout;
using namespace Layout::Floating;

constexpr const Vector2D DEFAULT_SIZE         = {640, 400};
constexpr double         KEEP_ON_SCREEN_X     = 48.0;
constexpr double         KEEP_ON_SCREEN_Y     = 32.0;
constexpr double         CASCADE_STEP         = 32.0;
constexpr int            REMEMBER_DEBOUNCE_MS = 1000;

static Vector2D          vecMax(const Vector2D& a, const Vector2D& b) {
    return {std::max(a.x, b.x), std::max(a.y, b.y)};
}

static Vector2D vecClamp(const Vector2D& v, const Vector2D& lo, const Vector2D& hi) {
    return {std::clamp(v.x, lo.x, std::max(lo.x, hi.x)), std::clamp(v.y, lo.y, std::max(lo.y, hi.y))};
}

static bool isValidRememberedSize(const Vector2D& size) {
    return std::isfinite(size.x) && std::isfinite(size.y) && size.x >= 1.0 && size.y >= 1.0;
}

static bool isEligibleForAutoFloating(const PHLWINDOW& window) {
    if (!window || window->metadata().initialAppID().empty())
        return false;

    if (window->suggestsFloat() || window->backend().parent())
        return false;

    const auto TRAITS = window->backend().traits();
    if (TRAITS.overrideRedirect || TRAITS.fullscreen)
        return false;

    const auto& STATIC = window->m_ruleApplicator->static_;
    return !STATIC.size && !STATIC.position && !STATIC.center.value_or(false) && !STATIC.fullscreen.value_or(false) && !STATIC.maximize.value_or(false) &&
        STATIC.fullscreenStateInternal.value_or(0) == 0;
}

static bool reachableIn(const CBox& b, const CBox& a, double kx, double ky) {
    return b.x + b.w >= a.x + kx && b.x <= a.x + a.w - kx && b.y >= a.y && b.y <= a.y + a.h - ky;
}

struct SRememberedSizeStore {
    std::unordered_map<std::string, Vector2D> pending;
    SP<CEventLoopTimer>                       flushTimer;
    CEventLoopManager*                        timerManager = nullptr;

    void                                      clearTimer() {
        if (flushTimer) {
            flushTimer->cancel();
            if (g_pEventLoopManager && timerManager == g_pEventLoopManager.get())
                g_pEventLoopManager->removeTimer(flushTimer);
            flushTimer.reset();
        }
        timerManager = nullptr;
    }

    static std::optional<std::filesystem::path> stateDir() {
        if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg && xdg[0] != '\0')
            return std::filesystem::path(xdg) / "hyprlume" / "floating-sizes";

        if (const char* home = std::getenv("HOME"); home && home[0] != '\0')
            return std::filesystem::path(home) / ".local" / "state" / "hyprlume" / "floating-sizes";

        return std::nullopt;
    }

    static std::optional<std::string> hexEncodeAppId(std::string_view appId) {
        if (appId.empty() || appId.size() > 100)
            return std::nullopt;

        std::string hex;
        hex.reserve(appId.size() * 2);
        for (const unsigned char c : appId) {
            std::format_to(std::back_inserter(hex), "{:02x}", c);
        }
        return hex;
    }

    static std::optional<std::filesystem::path> pathForAppId(std::string_view appId) {
        const auto DIR = stateDir();
        const auto HEX = hexEncodeAppId(appId);
        if (!DIR || !HEX)
            return std::nullopt;

        return *DIR / *HEX;
    }

    std::optional<Vector2D> read(std::string_view appId) const {
        const auto PATH = pathForAppId(appId);
        if (!PATH)
            return std::nullopt;

        if (const auto IT = pending.find(PATH->string()); IT != pending.end())
            return IT->second;

        std::ifstream in(*PATH);
        if (!in.is_open())
            return std::nullopt;

        double w = 0.0;
        double h = 0.0;
        if (!(in >> w >> h) || !isValidRememberedSize({w, h}))
            return std::nullopt;

        return Vector2D{w, h};
    }

    void record(std::string_view appId, const Vector2D& size) {
        if (!isValidRememberedSize(size))
            return;

        const auto PATH = pathForAppId(appId);
        if (!PATH)
            return;

        pending[PATH->string()] = size;

        if (!g_pEventLoopManager) {
            clearTimer();
            flush();
            return;
        }

        if (!flushTimer || flushTimer->cancelled() || timerManager != g_pEventLoopManager.get()) {
            clearTimer();
            timerManager = g_pEventLoopManager.get();
            flushTimer   = makeShared<CEventLoopTimer>(std::chrono::milliseconds(REMEMBER_DEBOUNCE_MS), [this](SP<CEventLoopTimer>, void*) { flush(); }, nullptr);
            g_pEventLoopManager->addTimer(flushTimer);
        } else
            flushTimer->updateTimeout(std::chrono::milliseconds(REMEMBER_DEBOUNCE_MS));
    }

    void flush() {
        clearTimer();

        if (pending.empty())
            return;

        const auto ENTRIES = std::move(pending);
        pending.clear();

        for (const auto& [pathStr, size] : ENTRIES) {
            const std::filesystem::path PATH(pathStr);
            std::error_code             ec;
            std::filesystem::create_directories(PATH.parent_path(), ec);
            if (ec)
                continue;

            const std::filesystem::path TMP(std::format("{}.{}.new", pathStr, getpid()));
            {
                std::ofstream out(TMP, std::ios::trunc);
                if (!out.is_open())
                    continue;

                out << std::format("{} {}\n", std::round(size.x), std::round(size.y));
                out.flush();
                if (!out.good()) {
                    out.close();
                    std::filesystem::remove(TMP, ec);
                    continue;
                }
            }

            std::filesystem::rename(TMP, PATH, ec);
            if (ec)
                std::filesystem::remove(TMP, ec);
        }
    }
};

static SRememberedSizeStore& rememberedSizeStore() {
    static SRememberedSizeStore store;
    return store;
}

CDefaultFloatingAlgorithm::CDefaultFloatingAlgorithm() {
    m_windowCloseListener = Event::bus()->m_events.window.close.listen([this](PHLWINDOW window) { recordTargetSize(window); });

    m_exitListener = Event::bus()->m_events.exit.listen([this] {
        flushSpaceTargets();
        rememberedSizeStore().flush();
    });
}

CDefaultFloatingAlgorithm::~CDefaultFloatingAlgorithm() {
    try {
        if (g_pCompositor && g_pCompositor->m_isShuttingDown) {
            flushSpaceTargets();
            rememberedSizeStore().flush();
        }
    } catch (...) { ; }
}

void CDefaultFloatingAlgorithm::flushSpaceTargets() {
    if (!m_parent || !m_parent->space())
        return;

    for (const auto& weakTarget : m_parent->space()->targets()) {
        const auto TARGET = weakTarget.lock();
        if (TARGET && TARGET->floating())
            recordTargetSize(TARGET->window());
    }
}

void CDefaultFloatingAlgorithm::initAreaIfUnset() {
    if (m_haveArea || !m_parent || !m_parent->space())
        return;

    const auto AREA = m_parent->space()->workArea(true);
    if (AREA.empty())
        return;

    m_haveArea = true;
    m_area     = AREA;
}

void CDefaultFloatingAlgorithm::recordTargetSize(const PHLWINDOW& window) {
    if (!window || !m_parent || !m_parent->space() || window->m_workspace != m_parent->space()->workspace())
        return;

    if (!window->mapped() || (window->isHidden() && !window->isMinimized()) || !window->isFloating() || Fullscreen::controller()->isFullscreen(window))
        return;

    if (!isEligibleForAutoFloating(window))
        return;

    const auto TARGET = window->layoutTarget();
    if (!TARGET || !TARGET->floating())
        return;

    rememberedSizeStore().record(window->metadata().initialAppID(), TARGET->position().size());
}

std::optional<CBox> CDefaultFloatingAlgorithm::placeNewTarget(SP<ITarget> target, const std::optional<Vector2D>& desiredSize, bool hasClientPos, bool posOverridden) {
    if (!m_parent || !m_parent->space())
        return std::nullopt;

    const auto WINDOW = target->window();
    if (!WINDOW || !(WINDOW->m_state & Desktop::View::WINDOW_STATE_FIRST_MAP))
        return std::nullopt;

    if (posOverridden || hasClientPos)
        return std::nullopt;

    if (!isEligibleForAutoFloating(WINDOW))
        return std::nullopt;

    static auto        PPLACEMENT = CConfigValue<Config::STRING>("general:floating_placement");
    static auto        PWIDTHCAP  = CConfigValue<Config::FLOAT>("general:floating_width_cap");
    static auto        PHEIGHTCAP = CConfigValue<Config::FLOAT>("general:floating_height_cap");

    const auto         WORK_AREA = m_parent->space()->workArea(true);
    const auto         EXTENTS   = WINDOW->getWindowExtentsUnified(Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS);

    const Vector2D     ROOM      = vecMax(WORK_AREA.size() - EXTENTS.topLeft - EXTENTS.bottomRight, Vector2D{1, 1});
    const Vector2D     CAP_SCALE = {std::clamp(sc<double>(*PWIDTHCAP), 0.05, 1.0), std::clamp(sc<double>(*PHEIGHTCAP), 0.05, 1.0)};
    const Vector2D     CAP       = vecMax(ROOM * CAP_SCALE, Vector2D{1, 1});
    const Vector2D     MIN_HINT  = vecMax(target->minSize().value_or(Vector2D{1, 1}), Vector2D{1, 1});
    const Vector2D     MAX_HINT  = vecMax(target->maxSize().value_or(Math::VECTOR2D_MAX), MIN_HINT);

    const auto         REMEMBERED = rememberedSizeStore().read(WINDOW->metadata().initialAppID());
    const Vector2D     PREFERRED  = REMEMBERED.value_or(desiredSize ? vecClamp(*desiredSize, Vector2D{1, 1}, CAP) : CAP);
    const Vector2D     LIMIT      = vecMax(vecClamp(MAX_HINT, Vector2D{1, 1}, ROOM), MIN_HINT);
    const Vector2D     SIZE       = vecClamp(PREFERRED, MIN_HINT, LIMIT).round();

    const Vector2D     ORIGIN = WORK_AREA.pos() + EXTENTS.topLeft;
    const Vector2D     TRAVEL = vecMax(ROOM - SIZE, Vector2D{0, 0});
    const Vector2D     CENTER = (ORIGIN + TRAVEL / 2.0).round();

    const std::string& MODE = *PPLACEMENT;
    if (MODE == "center")
        return CBox{CENTER, SIZE};

    std::vector<CBox> occupied;
    for (const auto& weakOther : m_parent->space()->targets()) {
        const auto OTHER = weakOther.lock();
        if (!OTHER || OTHER == target || !OTHER->floating())
            continue;

        const auto OTHER_WIN = OTHER->window();
        if (!OTHER_WIN || OTHER_WIN->isHidden())
            continue;

        occupied.emplace_back(OTHER->position());
    }

    if (MODE == "cascade") {
        const double MAX_OFFSET      = std::max(TRAVEL.x, TRAVEL.y);
        const int    MAX_STEPS       = sc<int>(std::floor(MAX_OFFSET / CASCADE_STEP));
        const auto   POS_IS_OCCUPIED = [&occupied](const Vector2D& pos) { return std::ranges::any_of(occupied, [&pos](const CBox& b) { return b.pos() == pos; }); };

        for (int step = 0; step <= MAX_STEPS; ++step) {
            const double   OFFSET = step * CASCADE_STEP;
            const Vector2D POS    = vecClamp(CENTER + Vector2D{OFFSET, OFFSET}, ORIGIN, ORIGIN + TRAVEL).round();
            if (!POS_IS_OCCUPIED(POS))
                return CBox{POS, SIZE};
        }

        for (int step = 1; step <= MAX_STEPS; ++step) {
            const double   OFFSET = step * CASCADE_STEP;
            const Vector2D POS    = vecClamp(CENTER - Vector2D{OFFSET, OFFSET}, ORIGIN, ORIGIN + TRAVEL).round();
            if (!POS_IS_OCCUPIED(POS))
                return CBox{POS, SIZE};
        }

        return CBox{CENTER, SIZE};
    }

    // "smart" and unrecognized mode fallback
    constexpr std::array<double, 5> FRACTIONS = {0.5, 0.25, 0.75, 0.0, 1.0};
    CBox                            bestBox   = {CENTER, SIZE};
    double                          bestArea  = std::numeric_limits<double>::max();

    for (const double FY : FRACTIONS) {
        for (const double FX : FRACTIONS) {
            const Vector2D POS = (ORIGIN + TRAVEL * Vector2D{FX, FY}).round();
            const CBox     CANDIDATE{POS, SIZE};

            double         overlapArea = 0.0;
            for (const auto& other : occupied) {
                const CBox INTER = CANDIDATE.intersection(other);
                if (!INTER.empty())
                    overlapArea += INTER.w * INTER.h;
            }

            if (overlapArea <= 0.0)
                return CANDIDATE;

            if (overlapArea < bestArea) {
                bestArea = overlapArea;
                bestBox  = CANDIDATE;
            }
        }
    }

    return bestBox;
}

void CDefaultFloatingAlgorithm::newTarget(SP<ITarget> target) {
    initAreaIfUnset();

    const auto WORK_AREA    = m_parent->space()->workArea(true);
    const auto DESIRED_GEOM = target->desiredGeometry();
    const auto MONITOR_POS  = m_parent->space()->workspace()->m_monitor->logicalBox().pos();

    CBox       windowGeometry;

    if (!DESIRED_GEOM) {
        switch (DESIRED_GEOM.error()) {
            case GEOMETRY_INVALID_DESIRED: {
                // if the desired is invalid, we hide the window.
                if (target->type() == TARGET_TYPE_WINDOW)
                    dynamicPointerCast<CWindowTarget>(target)->window()->setHidden(true);
                return;
            }
            case GEOMETRY_NO_DESIRED: {
                // add a default geom
                windowGeometry = CBox{WORK_AREA.middle() - DEFAULT_SIZE / 2.F, DEFAULT_SIZE};
                break;
            }
        }
    } else {
        if (DESIRED_GEOM->pos)
            windowGeometry = CBox{DESIRED_GEOM->pos.value(), DESIRED_GEOM->size};
        else
            windowGeometry = CBox{WORK_AREA.middle() - DESIRED_GEOM->size / 2.F, DESIRED_GEOM->size};
    }

    bool posOverridden = false;

    if (target->window() && (target->window()->m_state & Desktop::View::WINDOW_STATE_FIRST_MAP)) {
        const auto WINDOW = target->window();

        // set this here so that expressions can use it. This could be wrong of course.
        WINDOW->sizeAnimation()->setValueAndWarp(DESIRED_GEOM ? DESIRED_GEOM->size : DEFAULT_SIZE);

        if (WINDOW->m_ruleApplicator->static_.size) {
            const auto COMPUTED = WINDOW->calculateExpression(*WINDOW->m_ruleApplicator->static_.size);
            if (!COMPUTED)
                LOG(Log::ERR, "failed to parse {} as an expression", WINDOW->m_ruleApplicator->static_.size->toString());
            else {
                windowGeometry.w = COMPUTED->x;
                windowGeometry.h = COMPUTED->y;

                // update the size for position expressions to use.
                WINDOW->sizeAnimation()->setValueAndWarp(*COMPUTED);
            }
        }

        if (WINDOW->m_ruleApplicator->static_.position) {
            const auto COMPUTED = WINDOW->calculateExpression(*WINDOW->m_ruleApplicator->static_.position);
            if (!COMPUTED)
                LOG(Log::ERR, "failed to parse {} as an expression", WINDOW->m_ruleApplicator->static_.position->toString());
            else {
                windowGeometry.x = COMPUTED->x + MONITOR_POS.x;
                windowGeometry.y = COMPUTED->y + MONITOR_POS.y;
                posOverridden    = true;
            }
        }

        if (WINDOW->m_ruleApplicator->static_.center.value_or(false)) {
            const auto POS   = WORK_AREA.middle() - windowGeometry.size() / 2.f;
            windowGeometry.x = POS.x;
            windowGeometry.y = POS.y;
            posOverridden    = true;
        }
    } else if (target->lastFloatingSize().x > 5 && target->lastFloatingSize().y > 5) {
        windowGeometry.w = target->lastFloatingSize().x;
        windowGeometry.h = target->lastFloatingSize().y;
    }

    if (!posOverridden && (!DESIRED_GEOM || !DESIRED_GEOM->pos))
        windowGeometry = CBox{WORK_AREA.middle() - windowGeometry.size() / 2.F, windowGeometry.size()};

    const std::optional<Vector2D> DESIRED_SIZE   = DESIRED_GEOM ? std::optional<Vector2D>{DESIRED_GEOM->size} : std::nullopt;
    const bool                    HAS_CLIENT_POS = DESIRED_GEOM && DESIRED_GEOM->pos;
    if (const auto PLACED = placeNewTarget(target, DESIRED_SIZE, HAS_CLIENT_POS, posOverridden); PLACED)
        target->setPositionGlobal(*PLACED);
    else {
        static auto PFORCEONSCREEN = CConfigValue<Config::INTEGER>("misc:new_float_force_onscreen");
        CBox        finalGeometry;
        switch (*PFORCEONSCREEN) {
            default:
            case 0: finalGeometry = windowGeometry; break;
            case 1: finalGeometry = fitBoxInWorkArea(windowGeometry, target, false); break;
            case 2: finalGeometry = fitBoxInWorkArea(windowGeometry, target, true); break;
        }

        const bool OVERRIDE_REDIRECT = target->window() && target->window()->backend().traits().overrideRedirect;
        if (!posOverridden && DESIRED_GEOM && DESIRED_GEOM->pos && !OVERRIDE_REDIRECT)
            setPositionGlobal(target, finalGeometry);
        else
            target->setPositionGlobal(finalGeometry);
    }

    // TODO: not very OOP, is it?
    if (const auto WTARGET = dynamicPointerCast<CWindowTarget>(target); WTARGET) {
        const auto PWINDOW = WTARGET->window();
        const auto TRAITS  = PWINDOW->backend().traits();

        if (TRAITS.suggestsNoBorder || (PWINDOW->backend().isX11() && TRAITS.overrideRedirect))
            PWINDOW->finishAnimation();

        if (!TRAITS.overrideRedirect)
            Desktop::windowState()->raise(PWINDOW);
        else
            PWINDOW->acknowledgeClientGeometry(PWINDOW->geometricBox(Desktop::View::IGeometric::GEOMETRIC_GOAL));
    }

    updateTarget(target);
}

void CDefaultFloatingAlgorithm::movedTarget(SP<ITarget> target, std::optional<Vector2D> focalPoint) {
    initAreaIfUnset();

    if (target->window() && (target->window()->m_state & Desktop::View::WINDOW_STATE_PINNED)) {
        // check if we intersect at all.

        const auto BOX = target->position();

        if (!m_parent->space() || !m_parent->space()->workspace() || !m_parent->space()->workspace()->m_monitor)
            return;

        const auto THIS_BOX = m_parent->space()->workspace()->m_monitor->logicalBox();

        if (!THIS_BOX.intersection(BOX).empty()) {
            updateTarget(target);
            return;
        }
    }

    auto       LAST_SIZE    = target->lastFloatingSize();
    const auto CURRENT_SIZE = target->position().size();

    // ignore positioning a dragged target
    if (g_layoutManager->dragController()->target() == target)
        return;

    if (LAST_SIZE.x < 5 || LAST_SIZE.y < 5) {
        const auto DESIRED = target->desiredGeometry();
        LAST_SIZE          = DESIRED ? DESIRED->size : DEFAULT_SIZE;
    }

    CBox wantPos;

    if (target->wasTiling()) {
        // Avoid floating toggles that don't change size, they aren't easily visible to the user
        if (std::abs(LAST_SIZE.x - CURRENT_SIZE.x) < 5 && std::abs(LAST_SIZE.y - CURRENT_SIZE.y) < 5)
            LAST_SIZE += Vector2D{10, 10};

        // calculate new position
        const auto OLD_CENTER = target->position().middle();

        // put around the current center
        wantPos = CBox{OLD_CENTER - LAST_SIZE / 2.F, LAST_SIZE};

    } else {
        // calculate new position
        const auto THIS_MON_POS = m_parent->space()->workspace()->m_monitor->m_position;
        const auto OLD_POS      = target->position().pos();
        const auto MON_FROM_OLD = State::monitorState()->query().vec(OLD_POS).run();
        const auto NEW_POS      = MON_FROM_OLD ? OLD_POS - MON_FROM_OLD->m_position + THIS_MON_POS : OLD_POS;

        wantPos = CBox{NEW_POS, LAST_SIZE};
    }

    setPositionGlobal(target, wantPos);

    updateTarget(target);
}

CBox CDefaultFloatingAlgorithm::fitBoxInWorkArea(const CBox& box, SP<ITarget> t, bool fully) {
    const auto WORK_AREA = m_parent->space()->workArea(true);
    const auto EXTENTS   = t->window() ? t->window()->getWindowExtentsUnified(Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS) : SBoxExtents{};
    CBox       targetBox = box.copy().addExtents(EXTENTS);

    if (fully) {
        targetBox.x = std::max(targetBox.x, WORK_AREA.x);
        targetBox.y = std::max(targetBox.y, WORK_AREA.y);

        if (targetBox.x + targetBox.w > WORK_AREA.x + WORK_AREA.w)
            targetBox.x = WORK_AREA.x + WORK_AREA.w - targetBox.w;

        if (targetBox.y + targetBox.h > WORK_AREA.y + WORK_AREA.h)
            targetBox.y = WORK_AREA.y + WORK_AREA.h - targetBox.h;

    } else {
        // If we'd move offscreen, place centerpoint on nearest edge instead
        if (targetBox.intersection(WORK_AREA).empty()) {

            targetBox.x = std::max(targetBox.x, WORK_AREA.x - (targetBox.w / 2.F));
            targetBox.y = std::max(targetBox.y, WORK_AREA.y - (targetBox.h / 2.F));

            if (targetBox.x > WORK_AREA.x + WORK_AREA.w)
                targetBox.x = WORK_AREA.x + WORK_AREA.w - (targetBox.w / 2.F);

            if (targetBox.y > WORK_AREA.y + WORK_AREA.h)
                targetBox.y = WORK_AREA.y + WORK_AREA.h - (targetBox.h / 2.F);
        }
    }

    return targetBox.addExtents(SBoxExtents{.topLeft = -EXTENTS.topLeft, .bottomRight = -EXTENTS.bottomRight});
}

void CDefaultFloatingAlgorithm::removeTarget(SP<ITarget> target) {
    target->rememberFloatingSize(target->position().size());
    m_datas.erase(target);
}

void CDefaultFloatingAlgorithm::resizeTarget(const Vector2D& Δ, SP<ITarget> target, eRectCorner corner) {
    auto pos = target->position();
    pos.w += Δ.x;
    pos.h += Δ.y;
    pos.translate(-Δ / 2.F);
    setPositionGlobal(target, pos);

    if (g_layoutManager->dragController()->target() == target)
        target->warpPositionSize();

    updateTarget(target);
}

void CDefaultFloatingAlgorithm::moveTarget(const Vector2D& Δ, SP<ITarget> target) {
    auto pos = target->position();
    pos.translate(Δ);
    setPositionGlobal(target, pos);

    if (g_layoutManager->dragController()->target() == target)
        target->warpPositionSize();

    updateTarget(target);
}

void CDefaultFloatingAlgorithm::swapTargets(SP<ITarget> a, SP<ITarget> b) {
    auto posABackup = a->position();
    setPositionGlobal(a, b->position());
    setPositionGlobal(b, posABackup);

    updateTarget(a);
    updateTarget(b);
}

void CDefaultFloatingAlgorithm::moveTargetInDirection(SP<ITarget> t, Math::eDirection dir, bool silent) {
    auto       pos  = t->position();
    auto       work = m_parent->space()->workArea(true);

    const auto EXTENTS = t->window() ? t->window()->getWindowExtentsUnified(Desktop::View::RESERVED_EXTENTS) : SBoxExtents{};

    switch (dir) {
        case Math::DIRECTION_LEFT: pos.x = work.x + EXTENTS.topLeft.x; break;
        case Math::DIRECTION_RIGHT: pos.x = work.x + work.w - pos.w - EXTENTS.bottomRight.x; break;
        case Math::DIRECTION_UP: pos.y = work.y + EXTENTS.topLeft.y; break;
        case Math::DIRECTION_DOWN: pos.y = work.y + work.h - pos.h - EXTENTS.bottomRight.y; break;
        default: LOG(Log::ERR, "Invalid direction in CDefaultFloatingAlgorithm::moveTargetInDirection"); break;
    }

    setPositionGlobal(t, pos);

    updateTarget(t);
}

void CDefaultFloatingAlgorithm::recenter(SP<ITarget> t) {
    if (!m_datas.contains(t)) {
        IFloatingAlgorithm::recenter(t);
        return;
    }

    setPositionGlobal(t, m_datas.at(t).lastBox);
    updateTarget(t);
}

void CDefaultFloatingAlgorithm::recalculate(eRecalculateReason reason) {
    if (!m_parent || !m_parent->space())
        return;

    if (m_defaultFullscreenHandler)
        m_defaultFullscreenHandler->syncTargetSizeAndPosition();

    const auto SPACE = m_parent->space();
    const auto AREA  = SPACE->workArea(true);
    if (AREA.empty())
        return;

    if (!m_haveArea) {
        m_haveArea = true;
        m_area     = AREA;
        return;
    }

    if (AREA == m_area)
        return;

    m_area = AREA;

    for (const auto& weakTarget : SPACE->targets()) {
        const auto TARGET = weakTarget.lock();
        if (!TARGET || !TARGET->floating() || g_layoutManager->dragController()->target() == TARGET)
            continue;

        const auto WINDOW = TARGET->window();
        if (!WINDOW || !WINDOW->mapped() || WINDOW->isHidden() || (WINDOW->m_state & Desktop::View::WINDOW_STATE_PINNED) || Fullscreen::controller()->isFullscreen(WINDOW))
            continue;

        CBox b = TARGET->position();
        b.w    = std::min(b.w, AREA.w);
        b.h    = std::min(b.h, AREA.h);
        b.x    = std::clamp(b.x, AREA.x, std::max(AREA.x, AREA.x + AREA.w - b.w));
        b.y    = std::clamp(b.y, AREA.y, std::max(AREA.y, AREA.y + AREA.h - b.h));
        b.round();

        if (b != TARGET->position())
            setTargetGeom(b, TARGET);
    }
}

void CDefaultFloatingAlgorithm::setTargetGeom(const CBox& geom, SP<ITarget> target) {
    setPositionGlobal(target, geom);

    updateTarget(target);
}

void CDefaultFloatingAlgorithm::updateTarget(SP<ITarget> t) {
    m_datas[t] = {.lastBox = t->position()};
}

CBox CDefaultFloatingAlgorithm::setPositionGlobal(SP<ITarget> t, const CBox& box) {
    CBox       b = box.copy();

    const auto MIN_HINT = t->minSize();
    const auto MAX_HINT = t->maxSize();
    if (MIN_HINT || MAX_HINT) {
        const Vector2D LO   = vecMax(MIN_HINT.value_or(Vector2D{1, 1}), Vector2D{1, 1});
        const Vector2D HI   = vecMax(MAX_HINT.value_or(Math::VECTOR2D_MAX), LO);
        const Vector2D SIZE = vecClamp(b.size(), LO, HI);
        if (SIZE != b.size())
            b = CBox{b.middle() - SIZE / 2.0, SIZE};
    }

    const bool PINNED = t->window() && (t->window()->m_state & Desktop::View::WINDOW_STATE_PINNED);
    if (!PINNED && m_parent && m_parent->space()) {
        const double KX = std::min(KEEP_ON_SCREEN_X, b.w);
        const double KY = std::min(KEEP_ON_SCREEN_Y, b.h);

        bool         reachable = false;
        for (const auto& mon : State::monitorState()->monitors()) {
            if (!mon)
                continue;

            const CBox MON_AREA = mon->logicalBoxMinusReserved();
            if (MON_AREA.empty())
                continue;

            if (reachableIn(b, MON_AREA, KX, KY)) {
                reachable = true;
                break;
            }
        }

        if (!reachable) {
            const CBox AREA = m_parent->space()->workArea(true);
            if (!AREA.empty()) {
                const double MIN_X = AREA.x + KX - b.w;
                const double MAX_X = std::max(MIN_X, AREA.x + AREA.w - KX);
                const double MIN_Y = AREA.y;
                const double MAX_Y = std::max(MIN_Y, AREA.y + AREA.h - KY);
                b.x                = std::clamp(b.x, MIN_X, MAX_X);
                b.y                = std::clamp(b.y, MIN_Y, MAX_Y);
            }
        }
    }

    CBox        adjustedBox;

    static auto PFORCEONSCREEN = CConfigValue<Config::INTEGER>("misc:float_force_onscreen");
    switch (*PFORCEONSCREEN) {
        // No no limits, we'll reach for the sky
        default:
        case 0: adjustedBox = b.copy(); break;

        // Must be partially visible
        case 1: adjustedBox = fitBoxInWorkArea(b, t, false); break;

        // Must be fully in-bounds
        case 2: adjustedBox = fitBoxInWorkArea(b, t, true); break;
    }

    t->setPositionGlobal(adjustedBox);
    return adjustedBox;
}
