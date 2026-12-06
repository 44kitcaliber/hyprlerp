#include "DataDevice.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include "../../managers/SeatManager.hpp"
#include "../../pointer/PointerManager.hpp"
#include "../../managers/eventLoop/EventLoopManager.hpp"
#include "../../Compositor.hpp"
#include "../../render/pass/TexPassElement.hpp"
#include "Seat.hpp"
#include "Compositor.hpp"
#include "../FractionalScale.hpp"
#include "../types/SurfaceRole.hpp"
#include "../../xwayland/XWayland.hpp"
#include "../../xwayland/Server.hpp"
#include "../../managers/input/InputManager.hpp"
#include "../../pointer/cursor/CursorShapeOverrideController.hpp"
#include "../../output/Monitor.hpp"
#include "../../render/Renderer.hpp"
#include "../../xwayland/Dnd.hpp"
#include "../../desktop/view/window/Window.hpp"
#include "../../event/EventBus.hpp"
using namespace Hyprutils::OS;

static std::optional<Vector2D> dndSurfaceOrigin(const SP<CWLSurfaceResource>& resource) {
    const auto SURF = Desktop::View::CWLSurface::fromResource(resource);
    if (!SURF)
        return std::nullopt;

    const auto BOX = SURF->getSurfaceBoxGlobal();
    if (!BOX.has_value())
        return std::nullopt;

    const auto WINDOW = Desktop::View::CWindow::fromView(SURF->view());
    return WINDOW ? WINDOW->surfaceOrigin(Desktop::View::IGeometric::GEOMETRIC_CURRENT) : BOX->pos();
}

static constexpr uint32_t DND_ACTIONS = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE | WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK;

class CDndIconSurfaceRole : public ISurfaceRole {
  public:
    eSurfaceRole role() override {
        return SURFACE_ROLE_DND_ICON;
    }
};

CWLDataOfferResource::CWLDataOfferResource(SP<CWlDataOffer> resource_, SP<IDataSource> source_) : m_source(source_), m_resource(resource_) {
    if UNLIKELY (!good())
        return;

    m_legacy = m_resource->version() < 3;

    if (m_source)
        m_sourceDestroy = m_source->m_events.destroy.listen([this] { m_dead = true; });

    m_resource->setDestroy([this](CWlDataOffer* r) { PROTO::data->destroyResource(this); });
    m_resource->setOnDestroy([this](CWlDataOffer* r) { PROTO::data->destroyResource(this); });

    m_resource->setAccept([this](CWlDataOffer* r, uint32_t serial, const char* mime) {
        if (!m_source) {
            LOG(Log::WARN, "Possible bug: Accept on an offer w/o a source");
            return;
        }

        if (m_dead) {
            LOG(Log::WARN, "Possible bug: Accept on an offer that's dead");
            return;
        }

        LOG(Log::DEBUG, "Offer {:x} accepts data from source {:x} with mime {}", (uintptr_t)this, (uintptr_t)m_source.get(), mime ? mime : "null");

        m_accepted = mime && std::ranges::contains(m_source->mimes(), mime);
        m_source->accepted(m_accepted ? mime : "");
    });

    m_resource->setReceive([this](CWlDataOffer* r, const char* mime, int fd) {
        CFileDescriptor sendFd{fd};
        if (!m_source) {
            LOG(Log::WARN, "Possible bug: Receive on an offer w/o a source");
            return;
        }

        if (m_dead) {
            LOG(Log::WARN, "Possible bug: Receive on an offer that's dead");
            return;
        }

        LOG(Log::DEBUG, "Offer {:x} asks to send data from source {:x}", (uintptr_t)this, (uintptr_t)m_source.get());

        m_source->send(mime ? mime : "", std::move(sendFd));
    });

    m_resource->setSetActions([this](CWlDataOffer* r, uint32_t actions, uint32_t preferred) {
        if (m_dead || !m_source)
            return;
        if (!m_source->hasDnd()) {
            r->error(WL_DATA_OFFER_ERROR_INVALID_OFFER, "set_actions is only valid for drag-and-drop offers");
            return;
        }
        if (actions & ~DND_ACTIONS) {
            r->error(WL_DATA_OFFER_ERROR_INVALID_ACTION_MASK, "Invalid drag-and-drop action mask");
            return;
        }
        if (preferred && (!std::has_single_bit(preferred) || !(preferred & actions))) {
            r->error(WL_DATA_OFFER_ERROR_INVALID_ACTION, "Preferred action must be a single supported action");
            return;
        }
        if (m_dropped && !m_inAsk)
            return;
        if (m_inAsk && preferred && !(preferred & m_source->actions())) {
            r->error(WL_DATA_OFFER_ERROR_INVALID_ACTION, "Final action is not supported by the source");
            return;
        }

        m_destinationActions = actions;
        m_preferredAction    = preferred;
        updateAction();
    });

    m_resource->setFinish([this](CWlDataOffer* r) {
        if (m_dead || !m_source)
            return;
        if (!m_source->hasDnd() || !m_dropped || !m_accepted || m_action == WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE || m_action == WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK) {
            r->error(WL_DATA_OFFER_ERROR_INVALID_FINISH, "Offer cannot be finished before an accepted drop and a final action");
            return;
        }

        m_dead = true;
        m_source->sendDndFinished();
    });
}

void CWLDataOfferResource::updateAction() {
    if (!m_source || m_dead || !m_source->hasDnd())
        return;

    const auto       DESTINATION_ACTIONS = m_resource->version() >= 3 ? m_destinationActions : sc<uint32_t>(WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    const auto       AVAILABLE           = m_source->actions() & DESTINATION_ACTIONS;
    const std::array PRIORITY            = {
        sc<wl_data_device_manager_dnd_action>(m_preferredAction),
        WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
        WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE,
        WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK,
    };
    const auto SELECTED = std::ranges::find_if(PRIORITY, [AVAILABLE](auto candidate) { return AVAILABLE & candidate; });
    const auto ACTION   = SELECTED == PRIORITY.end() ? WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE : *SELECTED;

    if (ACTION == m_action)
        return;

    m_action = ACTION;

    m_source->sendDndAction(m_action);
    if (m_resource->version() >= 3)
        m_resource->sendAction(m_action);
}

bool CWLDataOfferResource::good() {
    return m_resource->resource();
}

void CWLDataOfferResource::sendData() {
    if (!m_source)
        return;

    for (auto const& m : m_source->mimes()) {
        LOG(Log::DEBUG, " | offer {:x} supports mime {}", (uintptr_t)this, m);
        m_resource->sendOffer(m.c_str());
    }

    if (m_source->hasDnd()) {
        if (m_resource->version() >= 3)
            m_resource->sendSourceActions(m_source->actions());
        updateAction();
    }
}

eDataSourceType CWLDataOfferResource::type() {
    return DATA_SOURCE_TYPE_WAYLAND;
}

SP<CWLDataOfferResource> CWLDataOfferResource::getWayland() {
    return m_self.lock();
}

SP<CX11DataOffer> CWLDataOfferResource::getX11() {
    return nullptr;
}

SP<IDataSource> CWLDataOfferResource::getSource() {
    return m_source.lock();
}

CWLDataSourceResource::CWLDataSourceResource(SP<CWlDataSource> resource_, SP<CWLDataDeviceResource> device_) : m_device(device_), m_resource(resource_) {
    if UNLIKELY (!good())
        return;

    m_resource->setData(this);

    m_resource->setDestroy([this](CWlDataSource* r) {
        m_events.destroy.emit();
        PROTO::data->onDestroyDataSource(m_self);
        PROTO::data->destroyResource(this);
    });
    m_resource->setOnDestroy([this](CWlDataSource* r) {
        m_events.destroy.emit();
        PROTO::data->onDestroyDataSource(m_self);
        PROTO::data->destroyResource(this);
    });

    m_resource->setOffer([this](CWlDataSource* r, const char* mime) { m_mimeTypes.emplace_back(mime); });
    m_resource->setSetActions([this](CWlDataSource* r, uint32_t a) {
        LOG(Log::DEBUG, "DataSource {:x} actions {}", (uintptr_t)this, a);
        if (a & ~DND_ACTIONS || m_actionsSet || used()) {
            r->error(WL_DATA_SOURCE_ERROR_INVALID_ACTION_MASK, "Actions must be valid and set once before start_drag");
            return;
        }
        m_supportedActions = a;
        m_actionsSet       = true;
    });
}

CWLDataSourceResource::~CWLDataSourceResource() {
    m_events.destroy.emit();
    PROTO::data->onDestroyDataSource(m_self);
}

SP<CWLDataSourceResource> CWLDataSourceResource::fromResource(wl_resource* res) {
    auto data = sc<CWLDataSourceResource*>(sc<CWlDataSource*>(wl_resource_get_user_data(res))->data());
    return data ? data->m_self.lock() : nullptr;
}

bool CWLDataSourceResource::good() {
    return m_resource->resource();
}

void CWLDataSourceResource::accepted(const std::string& mime) {
    if (mime.empty()) {
        m_resource->sendTarget(nullptr);
        return;
    }

    if (std::ranges::find(m_mimeTypes, mime) == m_mimeTypes.end()) {
        LOG(Log::ERR, "Compositor/App bug: CWLDataSourceResource::sendAccepted with non-existent mime");
        return;
    }

    m_resource->sendTarget(mime.c_str());
}

std::vector<std::string> CWLDataSourceResource::mimes() {
    return m_mimeTypes;
}

void CWLDataSourceResource::send(const std::string& mime, CFileDescriptor fd) {
    if (std::ranges::find(m_mimeTypes, mime) == m_mimeTypes.end()) {
        LOG(Log::ERR, "Compositor/App bug: CWLDataSourceResource::sendAskSend with non-existent mime");
        return;
    }

    m_resource->sendSend(mime.c_str(), fd.get());
}

void CWLDataSourceResource::cancelled() {
    m_resource->sendCancelled();
}

bool CWLDataSourceResource::hasDnd() {
    return m_dnd;
}

bool CWLDataSourceResource::dndDone() {
    return m_dndSuccess;
}

void CWLDataSourceResource::error(uint32_t code, const std::string& msg) {
    m_resource->error(code, msg);
}

void CWLDataSourceResource::sendDndDropPerformed() {
    if (m_resource->version() < 3)
        return;
    m_resource->sendDndDropPerformed();
    m_dropped = true;
}

void CWLDataSourceResource::sendDndFinished() {
    m_dndSuccess = true;
    if (m_resource->version() < 3)
        return;
    m_resource->sendDndFinished();
}

void CWLDataSourceResource::sendDndAction(wl_data_device_manager_dnd_action a) {
    if (m_resource->version() < 3)
        return;
    m_resource->sendAction(a);
}

uint32_t CWLDataSourceResource::actions() {
    return m_resource->version() < 3 ? sc<uint32_t>(WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY) : m_supportedActions;
}

eDataSourceType CWLDataSourceResource::type() {
    return DATA_SOURCE_TYPE_WAYLAND;
}

CWLDataDeviceResource::CWLDataDeviceResource(SP<CWlDataDevice> resource_) : m_resource(resource_) {
    if UNLIKELY (!good())
        return;

    m_resource->setRelease([this](CWlDataDevice* r) { PROTO::data->destroyResource(this); });
    m_resource->setOnDestroy([this](CWlDataDevice* r) { PROTO::data->destroyResource(this); });

    m_client = m_resource->client();

    m_resource->setSetSelection([](CWlDataDevice* r, wl_resource* sourceR, uint32_t serial) {
        auto       source  = sourceR ? CWLDataSourceResource::fromResource(sourceR) : CSharedPointer<CWLDataSourceResource>{};
        const auto SEATRES = g_pSeatManager->seatResourceForClient(r->client());

        if (!SEATRES || !g_pSeatManager->serialValid(SEATRES, serial, false)) {
            LOG(Log::DEBUG, "Rejecting wl_data_device.set_selection with invalid serial {}", serial);
            if (source)
                source->cancelled();
            return;
        }

        if (!g_pSeatManager->m_selection.currentSelection.expired() && g_pSeatManager->m_selection.selectionSerial.has_value() &&
            sc<uint32_t>(serial - *g_pSeatManager->m_selection.selectionSerial) > UINT32_MAX / 2) {
            LOG(Log::DEBUG, "Rejecting wl_data_device.set_selection with superseded serial {} < {}", serial, *g_pSeatManager->m_selection.selectionSerial);
            if (source)
                source->cancelled();
            return;
        }

        if (!source) {
            const auto CURRENT = g_pSeatManager->m_selection.currentSelection.lock();
            if (CURRENT && CURRENT->type() == DATA_SOURCE_TYPE_WAYLAND) {
                const auto WL_CUR = dynamicPointerCast<CWLDataSourceResource>(CURRENT);
                if (WL_CUR && WL_CUR->m_device && WL_CUR->m_device->client() != r->client()) {
                    LOG(Log::DEBUG, "Ignoring wl_data_device.set_selection(NULL) from non-owner client");
                    return;
                }
            }
            LOG(Log::DEBUG, "Reset selection received");
            g_pSeatManager->setCurrentSelection(nullptr);
            return;
        }

        if (source && source->m_used)
            LOG(Log::WARN, "setSelection on a used resource. By protocol, this is a violation, but firefox et al insist on doing this.");

        source->markUsed();

        g_pSeatManager->setCurrentSelection(source);
        g_pSeatManager->m_selection.selectionSerial = serial;
    });

    m_resource->setStartDrag([](CWlDataDevice* r, wl_resource* sourceR, wl_resource* origin, wl_resource* icon, uint32_t serial) {
        auto source = sourceR ? CWLDataSourceResource::fromResource(sourceR) : CSharedPointer<CWLDataSourceResource>{};

        const auto SEATRES = g_pSeatManager->seatResourceForClient(r->client());
        const auto ORIGIN  = origin ? CWLSurfaceResource::fromResource(origin) : nullptr;
        const bool FOCUSED = (g_pSeatManager->m_state.pointerFocusResource && g_pSeatManager->m_state.pointerFocusResource->client() == r->client()) ||
            (g_pSeatManager->m_state.touchFocusResource && g_pSeatManager->m_state.touchFocusResource->client() == r->client());
        const bool HAS_IMPLICIT_GRAB = g_pInputManager->hasHeldButtons() || g_pInputManager->m_lastInputTouch;

        if (!SEATRES || !g_pSeatManager->serialValid(SEATRES, serial, false) || !ORIGIN || ORIGIN->client() != r->client() || !FOCUSED || !HAS_IMPLICIT_GRAB) {
            LOG(Log::DEBUG, "Rejecting wl_data_device.start_drag with invalid serial {}, origin, focus, or no held button", serial);
            if (source)
                source->cancelled();
            return;
        }

        const auto ICON = icon ? CWLSurfaceResource::fromResource(icon) : nullptr;
        if (ICON && ICON->m_role && ICON->m_role->role() != SURFACE_ROLE_UNASSIGNED && ICON->m_role->role() != SURFACE_ROLE_DND_ICON) {
            r->error(WL_DATA_DEVICE_ERROR_ROLE, "Given icon surface already has another role");
            if (source)
                source->cancelled();
            return;
        }

        if (source) {
            if (source->used() || source->m_used) {
                LOG(Log::WARN, "start_drag on a used data_source");
                source->cancelled();
                return;
            }
            source->markUsed();
            source->m_dnd = true;
        }

        PROTO::data->initiateDrag(source, ICON, ORIGIN);
    });
}

bool CWLDataDeviceResource::good() {
    return m_resource->resource();
}

wl_client* CWLDataDeviceResource::client() {
    return m_client;
}

void CWLDataDeviceResource::sendDataOffer(SP<IDataOffer> offer) {
    if (!offer)
        m_resource->sendDataOfferRaw(nullptr);
    else if (const auto WL = offer->getWayland(); WL)
        m_resource->sendDataOffer(WL->m_resource.get());
    //FIXME: X11
}

void CWLDataDeviceResource::sendEnter(uint32_t serial, SP<CWLSurfaceResource> surf, const Vector2D& local, SP<IDataOffer> offer) {
    if (!offer) {
        m_resource->sendEnterRaw(serial, surf->getResource()->resource(), wl_fixed_from_double(local.x), wl_fixed_from_double(local.y), nullptr);
    } else if (const auto WL = offer->getWayland(); WL) {
        m_resource->sendEnterRaw(serial, surf->getResource()->resource(), wl_fixed_from_double(local.x), wl_fixed_from_double(local.y), WL->m_resource->resource());
    }

    m_entered = surf;
}

void CWLDataDeviceResource::clearEntered() {
    m_entered.reset();
}

void CWLDataDeviceResource::sendLeave() {
    if (!m_entered)
        return;

    m_entered.reset();
    m_resource->sendLeave();
}

void CWLDataDeviceResource::sendMotion(uint32_t timeMs, const Vector2D& local) {
    m_resource->sendMotion(timeMs, wl_fixed_from_double(local.x), wl_fixed_from_double(local.y));
}

void CWLDataDeviceResource::sendDrop() {
    m_resource->sendDrop();
}

void CWLDataDeviceResource::sendSelection(SP<IDataOffer> offer) {
    if (!offer)
        m_resource->sendSelectionRaw(nullptr);
    else if (const auto WL = offer->getWayland(); WL)
        m_resource->sendSelection(WL->m_resource.get());
}

eDataSourceType CWLDataDeviceResource::type() {
    return DATA_SOURCE_TYPE_WAYLAND;
}

SP<CWLDataDeviceResource> CWLDataDeviceResource::getWayland() {
    return m_self.lock();
}

SP<CX11DataDevice> CWLDataDeviceResource::getX11() {
    return nullptr;
}

CWLDataDeviceManagerResource::CWLDataDeviceManagerResource(SP<CWlDataDeviceManager> resource_) : m_resource(resource_) {
    if UNLIKELY (!good())
        return;

    m_resource->setOnDestroy([this](CWlDataDeviceManager* r) { PROTO::data->destroyResource(this); });

    m_resource->setCreateDataSource([this](CWlDataDeviceManager* r, uint32_t id) {
        std::erase_if(m_sources, [](const auto& e) { return e.expired(); });

        const auto RESOURCE = PROTO::data->m_sources.emplace_back(makeShared<CWLDataSourceResource>(makeShared<CWlDataSource>(r->client(), r->version(), id), m_device.lock()));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::data->m_sources.pop_back();
            return;
        }

        if (!m_device)
            LOG(Log::WARN, "New data source before a device was created");

        RESOURCE->m_self = RESOURCE;

        m_sources.emplace_back(RESOURCE);

        LOG(Log::DEBUG, "New data source bound at {:x}", (uintptr_t)RESOURCE.get());
    });

    m_resource->setGetDataDevice([this](CWlDataDeviceManager* r, uint32_t id, wl_resource* seat) {
        const auto RESOURCE = PROTO::data->m_devices.emplace_back(makeShared<CWLDataDeviceResource>(makeShared<CWlDataDevice>(r->client(), r->version(), id)));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::data->m_devices.pop_back();
            return;
        }

        RESOURCE->m_self = RESOURCE;
        m_device         = RESOURCE;

        for (auto const& s : m_sources) {
            if (!s)
                continue;
            s->m_device = RESOURCE;
        }

        LOG(Log::DEBUG, "New data device bound at {:x}", (uintptr_t)RESOURCE.get());
    });
}

bool CWLDataDeviceManagerResource::good() {
    return m_resource->resource();
}

CWLDataDeviceProtocol::CWLDataDeviceProtocol(const wl_interface* iface, const int& ver, const std::string& name) : IWaylandProtocol(iface, ver, name) {
    g_pEventLoopManager->doLater([this]() {
        m_listeners.onKeyboardFocusChange   = g_pSeatManager->m_events.keyboardFocusChange.listen([this] { onKeyboardFocus(); });
        m_listeners.onDndPointerFocusChange = g_pSeatManager->m_events.dndPointerFocusChange.listen([this] { onDndPointerFocus(); });
    });
}

CWLDataDeviceProtocol::~CWLDataDeviceProtocol() {
    if (m_dndIdleMotionTimer && g_pEventLoopManager)
        g_pEventLoopManager->removeTimer(m_dndIdleMotionTimer);
}

void CWLDataDeviceProtocol::bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id) {
    const auto RESOURCE = m_managers.emplace_back(makeShared<CWLDataDeviceManagerResource>(makeShared<CWlDataDeviceManager>(client, ver, id)));

    if UNLIKELY (!RESOURCE->good()) {
        wl_client_post_no_memory(client);
        m_managers.pop_back();
        return;
    }

    LOG(Log::DEBUG, "New datamgr resource bound at {:x}", (uintptr_t)RESOURCE.get());
}

void CWLDataDeviceProtocol::destroyResource(CWLDataDeviceManagerResource* seat) {
    std::erase_if(m_managers, [&](const auto& other) { return other.get() == seat; });
}

void CWLDataDeviceProtocol::destroyResource(CWLDataDeviceResource* resource) {
    std::erase_if(m_devices, [&](const auto& other) { return other.get() == resource; });
}

void CWLDataDeviceProtocol::destroyResource(CWLDataSourceResource* resource) {
    std::erase_if(m_sources, [&](const auto& other) { return other.get() == resource; });
}

void CWLDataDeviceProtocol::destroyResource(CWLDataOfferResource* resource) {
    // refocusing below can destroy the offer
    const auto OFFER = resource->m_self.lock();
    if (OFFER && !OFFER->m_dead) {
        if (OFFER->m_dropped) {
            OFFER->m_dead = true;
            if (OFFER->m_source) {
                if (OFFER->m_legacy)
                    OFFER->m_source->sendDndFinished();
                else
                    OFFER->m_source->cancelled();
            }
        } else if (m_dnd.currentOffer == OFFER) {
            // Destroying an unwanted offer while hovering is valid per Wayland spec;
            // clear acceptance on the source without aborting the entire drag session.
            OFFER->m_dead = true;
            if (m_dnd.currentSource) {
                m_dnd.currentSource->accepted("");
                if (OFFER->m_action != WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE)
                    m_dnd.currentSource->sendDndAction(WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE);
            }
            m_dnd.currentOffer.reset();
        }
    }
    std::erase_if(m_offers, [&](const auto& other) { return other.get() == resource; });
}

SP<IDataDevice> CWLDataDeviceProtocol::dataDeviceForClient(wl_client* c) {
#ifndef NO_XWAYLAND
    if (g_pXWayland && g_pXWayland->m_server && c == g_pXWayland->m_server->m_xwaylandClient)
        return g_pXWayland->m_wm->getDataDevice();
#endif

    auto it = std::ranges::find_if(m_devices, [c](const auto& e) { return e->client() == c; });
    if (it == m_devices.end())
        return nullptr;
    return *it;
}

void CWLDataDeviceProtocol::sendSelectionToDevice(SP<IDataDevice> dev, SP<IDataSource> sel) {
    if (!sel) {
        dev->sendSelection(nullptr);
        return;
    }

    SP<IDataOffer> offer;

    if (const auto WL = dev->getWayland(); WL) {
        const auto OFFER = m_offers.emplace_back(makeShared<CWLDataOfferResource>(makeShared<CWlDataOffer>(WL->m_resource->client(), WL->m_resource->version(), 0), sel));
        if UNLIKELY (!OFFER->good()) {
            WL->m_resource->noMemory();
            m_offers.pop_back();
            return;
        }
        OFFER->m_source = sel;
        OFFER->m_self   = OFFER;
        offer           = OFFER;
    }
#ifndef NO_XWAYLAND
    else if (const auto X11 = dev->getX11(); X11)
        offer = g_pXWayland->m_wm->createX11DataOffer(g_pSeatManager->m_state.keyboardFocus.lock(), sel);
#endif

    if UNLIKELY (!offer) {
        LOG(Log::ERR, "No offer could be created in sendSelectionToDevice");
        return;
    }

    LOG(Log::DEBUG, "New {} offer {:x} for data source {:x}", offer->type() == DATA_SOURCE_TYPE_WAYLAND ? "wayland" : "X11", (uintptr_t)offer.get(), (uintptr_t)sel.get());

    dev->sendDataOffer(offer);
    if (const auto WL = offer->getWayland(); WL)
        WL->sendData();
    dev->sendSelection(offer);
}

void CWLDataDeviceProtocol::onDestroyDataSource(WP<CWLDataSourceResource> source) {
    if (m_dnd.currentSource == source)
        abortDrag();
}

void CWLDataDeviceProtocol::setSelection(SP<IDataSource> source) {
    for (auto const& o : m_offers) {
        if (o->m_source && o->m_source->hasDnd())
            continue;
        o->m_dead = true;
    }

    if (!source) {
        LOG(Log::DEBUG, "resetting selection");

        if (!g_pSeatManager->m_state.keyboardFocusResource)
            return;

        auto DESTDEVICE = dataDeviceForClient(g_pSeatManager->m_state.keyboardFocusResource->client());
        if (DESTDEVICE && DESTDEVICE->type() == DATA_SOURCE_TYPE_WAYLAND)
            sendSelectionToDevice(DESTDEVICE, nullptr);

        return;
    }

    LOG(Log::DEBUG, "New selection for data source {:x}", (uintptr_t)source.get());

    if (!g_pSeatManager->m_state.keyboardFocusResource)
        return;

    auto DESTDEVICE = dataDeviceForClient(g_pSeatManager->m_state.keyboardFocusResource->client());

    if (!DESTDEVICE) {
        LOG(Log::DEBUG, "CWLDataDeviceProtocol::setSelection: cannot send selection to a client without a data_device");
        return;
    }

    if (DESTDEVICE->type() != DATA_SOURCE_TYPE_WAYLAND) {
        LOG(Log::DEBUG, "CWLDataDeviceProtocol::setSelection: ignoring X11 data device");
        return;
    }

    sendSelectionToDevice(DESTDEVICE, source);
}

void CWLDataDeviceProtocol::updateSelection() {
    if (!g_pSeatManager->m_state.keyboardFocusResource)
        return;

    auto DESTDEVICE = dataDeviceForClient(g_pSeatManager->m_state.keyboardFocusResource->client());

    if (!DESTDEVICE) {
        LOG(Log::DEBUG, "CWLDataDeviceProtocol::onKeyboardFocus: cannot send selection to a client without a data_device");
        return;
    }

    if (DESTDEVICE->type() != DATA_SOURCE_TYPE_WAYLAND)
        return;

    sendSelectionToDevice(DESTDEVICE, g_pSeatManager->m_selection.currentSelection.lock());
}

void CWLDataDeviceProtocol::onKeyboardFocus() {
    for (auto const& o : m_offers) {
        if (o->m_source && o->m_source->hasDnd())
            continue;
        o->m_dead = true;
    }

    updateSelection();
}

void CWLDataDeviceProtocol::onDndPointerFocus() {
    updateDrag();
}

static constexpr auto DND_IDLE_MOTION_INITIAL_INTERVAL = std::chrono::milliseconds(20);
static constexpr auto DND_IDLE_MOTION_INTERVAL         = std::chrono::milliseconds(100);

void CWLDataDeviceProtocol::sendDndMotionAtPointer() {
    if (!m_dnd.focusedDevice || !g_pSeatManager->m_state.dndPointerFocus)
        return;

    const auto origin = dndSurfaceOrigin(g_pSeatManager->m_state.dndPointerFocus.lock());
    if (!origin.has_value())
        return;

    m_dnd.focusedDevice->sendMotion(Time::millis(Time::steadyNow()), m_dnd.touchPos.value_or(g_pInputManager->getMouseCoordsInternal()) - *origin);
}

void CWLDataDeviceProtocol::armDndIdleMotion(bool fastInitial) {
    if (!g_pEventLoopManager)
        return;

    if (!m_dndIdleMotionTimer) {
        m_dndIdleMotionTimer = makeShared<CEventLoopTimer>(
            std::nullopt,
            [this](SP<CEventLoopTimer> self, void* data) {
                if (!dndActive() || !m_dnd.focusedDevice)
                    return;

                sendDndMotionAtPointer();
                self->updateTimeout(DND_IDLE_MOTION_INTERVAL);
            },
            nullptr);
        g_pEventLoopManager->addTimer(m_dndIdleMotionTimer);
    }

    if (!m_dnd.focusedDevice) {
        m_dndIdleMotionTimer->updateTimeout(std::nullopt);
        return;
    }

    m_dndIdleMotionTimer->updateTimeout(fastInitial ? DND_IDLE_MOTION_INITIAL_INTERVAL : DND_IDLE_MOTION_INTERVAL);
}

void CWLDataDeviceProtocol::onDndMotion(const Vector2D& pos) {
    if (!dndActive())
        return;

    if (m_dnd.focusedDevice && g_pSeatManager->m_state.dndPointerFocus) {
        const auto origin = dndSurfaceOrigin(g_pSeatManager->m_state.dndPointerFocus.lock());
        if (origin.has_value()) {
            m_dnd.focusedDevice->sendMotion(Time::millis(Time::steadyNow()), pos - *origin);
            LOG(Log::DEBUG, "Drag motion {}", pos - *origin);
        }
    }
    armDndIdleMotion(false);
}

bool CWLDataDeviceProtocol::onDndMouseButton(uint32_t button, wl_pointer_button_state state) {
    if (!dndActive())
        return false;

    // X11-originated drags must deliver button release to XWayland so the X11 source sends XdndDrop/XdndLeave.
    if (m_dnd.x11Originated)
        return false;

    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        if (!m_dnd.dragButton.has_value() || *m_dnd.dragButton == button || !g_pInputManager->hasHeldButtons()) {
            LOG(Log::DEBUG, "Dropping drag on mouseUp (button {})", button);
            dropDrag();
            return true;
        }
    }
    return true;
}

bool CWLDataDeviceProtocol::isX11OriginatedDnd() {
    return dndActive() && m_dnd.x11Originated;
}

void CWLDataDeviceProtocol::initiateX11Drag(SP<IDataSource> source) {
    if (!source)
        return;
    initiateDrag(source, nullptr, nullptr, true);
}

void CWLDataDeviceProtocol::dropX11Drag() {
    if (!isX11OriginatedDnd())
        return;
    dropDrag();
}

void CWLDataDeviceProtocol::abortX11Drag() {
    if (!isX11OriginatedDnd())
        return;
    abortDrag();
}

void CWLDataDeviceProtocol::updateX11DragActions() {
    if (!isX11OriginatedDnd() || !m_dnd.currentOffer)
        return;
    const auto OFFER = m_dnd.currentOffer.lock();
    if (!OFFER || OFFER->m_dead || !OFFER->m_source)
        return;
    if (OFFER->m_resource->version() >= 3)
        OFFER->m_resource->sendSourceActions(OFFER->m_source->actions());
    OFFER->updateAction();
}

void CWLDataDeviceProtocol::initiateDrag(WP<IDataSource> currentSource, SP<CWLSurfaceResource> dragSurface, SP<CWLSurfaceResource> origin, bool x11Originated) {

    if (dndActive()) {
        LOG(Log::WARN, "New drag started while old drag still active??");
        abortDrag();
    }

    if (!x11Originated) {
        Pointer::Cursor::overrideController->setOverride("grabbing", Pointer::Cursor::CURSOR_OVERRIDE_DND);
        m_dnd.overriddenCursor = true;
    }

    if (g_pInputManager->m_lastInputTouch)
        m_dnd.touchPos = g_pInputManager->m_touchData.lastTouchPos;
    else if (!x11Originated)
        m_dnd.dragButton = g_pInputManager->lastHeldButton();

    LOG(Log::DEBUG, "initiateDrag: source {:x}, surface: {:x}, origin: {:x}, x11={}", (uintptr_t)currentSource.get(), (uintptr_t)dragSurface.get(), (uintptr_t)origin.get(),
        x11Originated);

    m_dnd.x11Originated = x11Originated;

    if (auto src = currentSource.lock(); src) {
        if (auto wlSrc = dynamicPointerCast<CWLDataSourceResource>(src); wlSrc)
            wlSrc->m_used = true;
        m_dnd.currentSource = currentSource;
        m_dnd.internalOnly  = false;
    } else {
        m_dnd.currentSource.reset();
        m_dnd.internalOnly = true;
    }

    m_dnd.originSurface = origin;
    m_dnd.dndSurface    = dragSurface;
    if (dragSurface) {
        if (!dragSurface->m_role || dragSurface->m_role->role() != SURFACE_ROLE_DND_ICON)
            dragSurface->m_role = makeShared<CDndIconSurfaceRole>();
        dragSurface->m_pending.updated.bits.dndIcon = true;
        // Per Wayland spec, destroying the drag icon surface only removes the icon, never aborts the drag.
        m_dnd.dndSurfaceDestroy = dragSurface->m_events.destroy.listen([this] {
            if (m_dnd.lastDamageBox.has_value()) {
                g_pHyprRenderer->damageBox(*m_dnd.lastDamageBox);
                m_dnd.lastDamageBox.reset();
            }
            m_dnd.dndSurface.reset();
            m_dnd.dndSurfaceCommit.reset();
            m_dnd.dndSurfaceDestroy.reset();
        });
        m_dnd.dndSurfaceCommit = dragSurface->m_events.commit.listen([this] {
            if (!m_dnd.dndSurface)
                return;
            if (m_dnd.dndSurface->m_current.texture && !m_dnd.dndSurface->m_mapped) {
                m_dnd.dndSurface->map();
                return;
            }

            if (!m_dnd.dndSurface->m_current.texture && m_dnd.dndSurface->m_mapped) {
                m_dnd.dndSurface->unmap();
                return;
            }
        });
    }

    if (!x11Originated) {
        m_dnd.touchUp = Event::bus()->m_events.input.touch.up.listen([this](ITouch::SUpEvent e, Event::SCallbackInfo&) {
            LOG(Log::DEBUG, "Dropping drag on touchUp");
            dropDrag();
        });

        m_dnd.tabletTip = Event::bus()->m_events.input.tablet.tip.listen([this](CTablet::STipEvent e, Event::SCallbackInfo&) {
            if (!e.in) {
                LOG(Log::DEBUG, "Dropping drag on tablet tipUp");
                dropDrag();
            }
        });

        m_dnd.touchMove = Event::bus()->m_events.input.touch.motion.listen([this](ITouch::SMotionEvent e, Event::SCallbackInfo&) {
            if (m_dnd.focusedDevice && g_pSeatManager->m_state.dndPointerFocus) {
                const auto origin = dndSurfaceOrigin(g_pSeatManager->m_state.dndPointerFocus.lock());
                if (!origin.has_value())
                    return;

                const auto POS = g_pInputManager->m_touchData.lastTouchPos;

                m_dnd.touchPos = POS;

                m_dnd.focusedDevice->sendMotion(e.timeMs, POS - *origin);
                LOG(Log::DEBUG, "Drag motion {}", POS - *origin);
            }
        });

        const auto LASTDNDFOCUS = g_pInputManager->m_lastInputTouch ? WP<CWLSurfaceResource>{origin} : g_pSeatManager->m_state.dndPointerFocus;
        g_pSeatManager->setPointerFocus(nullptr, {});
        g_pSeatManager->m_state.dndPointerFocus = LASTDNDFOCUS;

        updateDrag();
    } else {
        // For X11-originated drags, keep XWayland's wl_pointer focus intact so the X11 source
        // continues receiving pointer motion and release; find the Wayland target under the cursor.
        g_pSeatManager->m_state.dndPointerFocus.reset();
        g_pInputManager->simulateMouseMovement();
    }
}

void CWLDataDeviceProtocol::updateDrag() {
    if (!dndActive())
        return;

    if (m_dnd.focusedDevice)
        m_dnd.focusedDevice->sendLeave();

    m_dnd.focusedDevice.reset();
    if (m_dnd.currentOffer) {
        if (m_dnd.currentSource) {
            m_dnd.currentSource->accepted("");
            if (m_dnd.currentOffer->m_action != WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE)
                m_dnd.currentSource->sendDndAction(WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE);
        }
        m_dnd.currentOffer->m_dead = true;
        m_dnd.currentOffer.reset();
    } else if (m_dnd.currentSource) {
        m_dnd.currentSource->accepted("");
        m_dnd.currentSource->sendDndAction(WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE);
    }

    auto surface = g_pSeatManager->m_state.dndPointerFocus.lock();
    if (!surface) {
        armDndIdleMotion(false);
        return;
    }

    if (m_dnd.internalOnly && (!m_dnd.originSurface || surface->client() != m_dnd.originSurface->client())) {
        armDndIdleMotion(false);
        return;
    }

    m_dnd.focusedDevice = dataDeviceForClient(surface->client());

    if (!m_dnd.focusedDevice || (m_dnd.x11Originated && m_dnd.focusedDevice->type() != DATA_SOURCE_TYPE_WAYLAND)) {
        m_dnd.focusedDevice.reset();
        armDndIdleMotion(false);
        return;
    }

    SP<IDataOffer> offer;

    if (!m_dnd.internalOnly) {
        if (const auto WL = m_dnd.focusedDevice->getWayland(); WL) {
            const auto OFFER = m_offers.emplace_back(
                makeShared<CWLDataOfferResource>(makeShared<CWlDataOffer>(WL->m_resource->client(), WL->m_resource->version(), 0), m_dnd.currentSource.lock()));
            if (!OFFER->good()) {
                WL->m_resource->noMemory();
                m_offers.pop_back();
                return;
            }
            OFFER->m_self      = OFFER;
            m_dnd.currentOffer = OFFER;
            offer              = OFFER;
        }
#ifndef NO_XWAYLAND
        else if (const auto X11 = m_dnd.focusedDevice->getX11(); X11)
            offer = g_pXWayland->m_wm->createX11DataOffer(surface, m_dnd.currentSource.lock());
#endif

        if (!offer) {
            LOG(Log::ERR, "No offer could be created in updateDrag");
            m_dnd.focusedDevice.reset();
            armDndIdleMotion(false);
            return;
        }

        LOG(Log::DEBUG, "New {} dnd offer {:x} for data source {:x}", offer->type() == DATA_SOURCE_TYPE_WAYLAND ? "wayland" : "X11", (uintptr_t)offer.get(),
            (uintptr_t)m_dnd.currentSource.get());

        m_dnd.focusedDevice->sendDataOffer(offer);
        if (const auto WL = offer->getWayland(); WL)
            WL->sendData();
    }

    Vector2D enterLocal = surface->m_current.size / 2.F;
    if (const auto ORIGIN = dndSurfaceOrigin(surface); ORIGIN.has_value()) {
        const auto POS = m_dnd.touchPos.value_or(g_pInputManager->getMouseCoordsInternal());
        enterLocal     = POS - *ORIGIN;
    }
    m_dnd.focusedDevice->sendEnter(wl_display_next_serial(g_pCompositor->m_wlDisplay), surface, enterLocal, offer);
    // Send an immediate motion so X11 gets initial XdndPosition and GTK4 can accept right away,
    // then arm a fast 20ms follow-up tick for async targets like Chromium's dragover.
    m_dnd.focusedDevice->sendMotion(Time::millis(Time::steadyNow()), enterLocal);
    armDndIdleMotion(true);
}

void CWLDataDeviceProtocol::cleanupDndState() {
    if (m_dndIdleMotionTimer)
        m_dndIdleMotionTimer->updateTimeout(std::nullopt);

    if (m_dnd.lastDamageBox.has_value())
        g_pHyprRenderer->damageBox(*m_dnd.lastDamageBox);

    if (m_dnd.overriddenCursor)
        Pointer::Cursor::overrideController->unsetOverride(Pointer::Cursor::CURSOR_OVERRIDE_DND);

    m_dnd = {};

    g_pInputManager->simulateMouseMovement();
}

void CWLDataDeviceProtocol::dropDrag() {
    if (!canDrop()) {
        if (dndActive())
            abortDrag();
        return;
    }

    if (m_dnd.currentOffer) {
        m_dnd.currentOffer->m_dropped = true;
        m_dnd.currentOffer->m_inAsk   = m_dnd.currentOffer->m_action == WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK;
    }
    // The protocol doesn't specify the order, but Weston, KWin and wlroots all send drop first.
    // Chromium relies on this: dnd_drop_performed clears its drop target, losing same-client drops if sent first.
    m_dnd.focusedDevice->sendDrop();
    if (m_dnd.currentSource)
        m_dnd.currentSource->sendDndDropPerformed();

    // Per Wayland spec, do NOT send wl_data_device.leave after wl_data_device.drop;
    // the offer stays alive until the client calls finish() and destroys it.
    if (const auto WL = m_dnd.focusedDevice->getWayland(); WL)
        WL->clearEntered();

    cleanupDndState();
}

bool CWLDataDeviceProtocol::canDrop() {
    if (!dndActive() || !m_dnd.focusedDevice)
        return false;

    if (m_dnd.internalOnly)
        return true;

    if (!m_dnd.currentSource)
        return false;

    if (m_dnd.currentOffer) {
        if (m_dnd.currentOffer->m_dead)
            return false;
        // v1/v2 don't require MIME acceptance before drop
        return m_dnd.currentOffer->m_action != WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE && (m_dnd.currentOffer->m_resource->version() < 3 || m_dnd.currentOffer->m_accepted);
    }

#ifndef NO_XWAYLAND
    if (const auto X11 = m_dnd.focusedDevice->getX11(); X11)
        return X11->isAccepted();
#endif

    return false;
}

void CWLDataDeviceProtocol::abortDrag() {
    if (!m_dnd.focusedDevice && !m_dnd.currentSource && !m_dnd.internalOnly)
        return;

    auto focusedDevice = m_dnd.focusedDevice.lock();
    auto currentOffer  = m_dnd.currentOffer.lock();
    auto currentSource = m_dnd.currentSource.lock();

    if (focusedDevice) {
        focusedDevice->sendLeave();
#ifndef NO_XWAYLAND
        if (auto x11Device = focusedDevice->getX11(); x11Device)
            x11Device->forceCleanupDnd();
#endif
    }

    if (currentOffer)
        currentOffer->m_dead = true;
    if (currentSource)
        currentSource->cancelled();

    cleanupDndState();
}

void CWLDataDeviceProtocol::renderDND(Render::CRenderContext& ctx, PHLMONITOR pMonitor, const Time::steady_tp& when) {
    if (!m_dnd.dndSurface || !m_dnd.dndSurface->m_current.texture)
        return;

    if (pMonitor) {
        m_dnd.dndSurface->enter(pMonitor);
        if (PROTO::fractional)
            PROTO::fractional->sendScale(m_dnd.dndSurface.lock(), pMonitor->m_scale);
    }

    const auto POS = m_dnd.touchPos.value_or(g_pInputManager->getMouseCoordsInternal());

    Vector2D   surfacePos = POS;

    surfacePos += m_dnd.dndSurface->m_current.offset;

    CBox                         box = CBox{surfacePos, m_dnd.dndSurface->m_current.size}.translate(-pMonitor->m_position).scale(pMonitor->m_scale).round();

    CTexPassElement::SRenderData data;
    data.tex = m_dnd.dndSurface->m_current.texture;
    data.box = box;
    g_pHyprRenderer->addPassElement(ctx, makeUnique<CTexPassElement>(std::move(data)));

    CBox damageBox = CBox{surfacePos, m_dnd.dndSurface->m_current.size}.expand(5);
    if (m_dnd.lastDamageBox.has_value() && *m_dnd.lastDamageBox != damageBox)
        g_pHyprRenderer->damageBox(*m_dnd.lastDamageBox);
    g_pHyprRenderer->damageBox(damageBox);
    m_dnd.lastDamageBox = damageBox;

    m_dnd.dndSurface->frame(when);
}

bool CWLDataDeviceProtocol::dndActive() {
    return !!m_dnd.currentSource || m_dnd.internalOnly;
}

void CWLDataDeviceProtocol::abortDndIfPresent() {
    if (!dndActive())
        return;
    abortDrag();
}
