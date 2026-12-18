#include "Target.hpp"
#include "../space/Space.hpp"
#include "../algorithm/Algorithm.hpp"
#include "../algorithm/FloatingAlgorithm.hpp"
#include "../../debug/log/Logger.hpp"
#include "../../desktop/view/window/Window.hpp"
#include "../../event/EventBus.hpp"
#include "../../fullscreen/FullscreenController.hpp"
#include "../../ipc/s2/S2.hpp"

#include <hyprutils/utils/ScopeGuard.hpp>

using namespace Layout;
using namespace Hyprutils::Utils;

void ITarget::setPositionGlobal(const STargetBox& box, uint8_t flags) {
    m_box = box;
    if (floating()) {
        m_box.logicalBox.round();
        m_box.visualBox.round();
    }

    // Update floating window target's m_datas

    const auto SELF = m_self.lock();

    if ((flags & Layout::TARGET_UPDATE_NO_UPDATE_RESTORE_CACHE) || m_ghostSpace || !floating() || !m_space || !m_space->algorithm() || !SELF ||
        Fullscreen::controller()->isFullscreen(SELF->window()))
        return;

    const auto& FLOAT_ALGO = m_space->algorithm()->floatingAlgo();
    if (!FLOAT_ALGO)
        return;

    FLOAT_ALGO->updateTarget(SELF);
}

void ITarget::setPositionGlobal(const CBox& box, uint8_t flags) {
    setPositionGlobal({.logicalBox = box}, flags);
}

void ITarget::assignToSpace(const SP<CSpace>& space, std::optional<Vector2D> focalPoint) {
    if (m_space == space && !m_ghostSpace)
        return;

    const auto OLD_SPACE      = m_space;
    const bool HAD_SPACE      = !!OLD_SPACE;
    const bool OLD_FLOAT_MODE = OLD_SPACE && OLD_SPACE->algorithm() && OLD_SPACE->algorithm()->isFloatingMode();
    const bool NEW_FLOAT_MODE = space && space->algorithm() && space->algorithm()->isFloatingMode();
    const bool SHOULD_ADAPT   = HAD_SPACE && !m_ghostSpace && space && OLD_FLOAT_MODE != NEW_FLOAT_MODE && floating() != NEW_FLOAT_MODE &&
        CAlgorithm::canAdaptToWorkspaceMode(m_self.lock(), NEW_FLOAT_MODE);

    if (SHOULD_ADAPT) {
        if (const auto W = window(); W && Fullscreen::controller()->getFullscreenModes(W).internal == Fullscreen::FSMODE_MAXIMIZED)
            Fullscreen::controller()->setFullscreenMode(W, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE);
    }

    if (m_space && !m_ghostSpace)
        m_space->remove(m_self.lock());

    bool adaptedFloating = false;
    if (SHOULD_ADAPT && floating() != NEW_FLOAT_MODE) {
        setFloating(NEW_FLOAT_MODE);
        adaptedFloating = true;
    }

    m_space = space;

    if (space && HAD_SPACE) {
        if (adaptedFloating && NEW_FLOAT_MODE)
            setWasTiling(true);
        space->move(m_self.lock(), focalPoint);
        if (adaptedFloating && NEW_FLOAT_MODE)
            setWasTiling(false);
    } else if (space)
        space->add(m_self.lock());

    if (!space)
        LOG(Log::WARN, "ITarget: assignToSpace with a null space?");

    m_ghostSpace = false;

    onUpdateSpace();

    if (adaptedFloating) {
        if (const auto W = window()) {
            IPC::Socket2::sock()->postEvent({
                .event = "changefloatingmode",
                .data  = std::format("{:x},{}", rc<uintptr_t>(W.get()), sc<int>(floating())),
            });
            Event::bus()->m_events.window.floating.emit(W);
        }
    }
}

void ITarget::setSpaceGhost(const SP<CSpace>& space) {
    if (m_space)
        assignToSpace(nullptr);

    m_space = space;

    m_ghostSpace = true;
}

SP<CSpace> ITarget::space() const {
    return m_space;
}

PHLWORKSPACE ITarget::workspace() const {
    if (!m_space)
        return nullptr;

    return m_space->workspace();
}

CBox ITarget::position() const {
    return m_box.logicalBox;
}

void ITarget::rememberFloatingSize(const Vector2D& size) {
    m_floatingSize = size;
}

Vector2D ITarget::lastFloatingSize() const {
    return m_floatingSize;
}

void ITarget::recalc() {
    // Reapply existing geometry without updating the restore cache
    setPositionGlobal(m_box, TARGET_UPDATE_NO_UPDATE_RESTORE_CACHE);
}

void ITarget::setPseudo(bool x) {
    if (m_pseudo == x)
        return;

    m_pseudo = x;

    recalc();
}

bool ITarget::isPseudo() const {
    return m_pseudo;
}

void ITarget::setPseudoSize(const Vector2D& size) {
    m_pseudoSize = size;

    recalc();
}

Vector2D ITarget::pseudoSize() {
    return m_pseudoSize;
}

void ITarget::swap(SP<ITarget> b) {
    const auto IS_FLOATING   = floating();
    const auto IS_FLOATING_B = b->floating();

    // Keep workspaces alive during a swap: moving one window will unref the ws

    const auto  PWS1 = workspace();
    const auto  PWS2 = b->workspace();

    CScopeGuard x([&] {
        b->setFloating(IS_FLOATING);
        setFloating(IS_FLOATING_B);

        // update the spaces
        b->onUpdateSpace();
        onUpdateSpace();

        // Update the restore caches after floating states and space ownership have been swapped
        if (IS_FLOATING_B && space())
            space()->algorithm()->floatingAlgo()->updateTarget(m_self.lock());
        if (IS_FLOATING && b->space())
            b->space()->algorithm()->floatingAlgo()->updateTarget(b);
    });

    if (b->space() == m_space) {
        // simplest
        m_space->swap(m_self.lock(), b);
        m_space->recalculate();
        return;
    }

    // spaces differ
    if (m_space)
        m_space->swap(m_self.lock(), b);
    if (b->space())
        b->space()->swap(b, m_self.lock());

    std::swap(m_space, b->m_space);

    // recalc both
    if (m_space)
        m_space->recalculate();
    if (b->space())
        b->space()->recalculate();
}

bool ITarget::wasTiling() const {
    return m_wasTiling;
}

void ITarget::setWasTiling(bool x) {
    m_wasTiling = x;
}
