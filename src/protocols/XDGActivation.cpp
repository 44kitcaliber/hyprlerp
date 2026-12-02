#include "XDGActivation.hpp"
#include "../managers/TokenManager.hpp"
#include "../Compositor.hpp"
#include "../managers/SeatManager.hpp"
#include "core/Compositor.hpp"
#include "core/Seat.hpp"
#include <algorithm>

static constexpr const size_t               MAX_TOKENS_IN_CACHE   = 1024;
static constexpr const size_t               MAX_TOKENS_PER_CLIENT = 16;
static constexpr const std::chrono::seconds TOKEN_LIFETIME{30};

CHyprlandActivationToken::CHyprlandActivationToken(wl_client* client, bool canActivate, uint64_t mintedInputGen) :
    m_token(g_pTokenManager->registerNewToken({}, TOKEN_LIFETIME)), m_canActivate(canActivate), m_client(client), m_expiresAt(std::chrono::steady_clock::now() + TOKEN_LIFETIME),
    m_mintedInputGen(mintedInputGen) {
    ;
}

CHyprlandActivationToken::~CHyprlandActivationToken() {
    g_pTokenManager->removeToken(g_pTokenManager->getToken(m_token));
}

bool CHyprlandActivationToken::canActivate() const {
    return m_canActivate;
}

const std::string& CHyprlandActivationToken::token() const {
    return m_token;
}

wl_client* CHyprlandActivationToken::client() const {
    return m_client;
}

std::chrono::steady_clock::time_point CHyprlandActivationToken::expiresAt() const {
    return m_expiresAt;
}

uint64_t CHyprlandActivationToken::mintedInputGen() const {
    return m_mintedInputGen;
}

CXDGActivationToken::CXDGActivationToken(SP<CXdgActivationTokenV1> resource_) : m_resource(resource_) {
    if UNLIKELY (!resource_->resource())
        return;

    m_resource->setDestroy([this](CXdgActivationTokenV1* r) { PROTO::activation->destroyToken(this); });
    m_resource->setOnDestroy([this](CXdgActivationTokenV1* r) { PROTO::activation->destroyToken(this); });

    m_resource->setSetSerial([this](CXdgActivationTokenV1* r, uint32_t serial_, wl_resource* seat) { m_serial = serial_; });

    m_resource->setSetAppId([this](CXdgActivationTokenV1* r, const char* appid) { m_appID = appid; });

    m_resource->setSetSurface([this](CXdgActivationTokenV1* r, wl_resource* surface) {
        m_hasSurface = true;
        m_surface    = surface ? CWLSurfaceResource::fromResource(surface) : nullptr;
    });

    m_resource->setCommit([this](CXdgActivationTokenV1* r) {
        auto rej = [this] {
            // is this fucking correct? Or should we just never send done???
            m_resource->sendDone("");
        };

        // TODO: should we send a protocol error of already_used here
        // if it was used? the protocol spec doesn't say _when_ it should be sent...
        if UNLIKELY (m_committed) {
            LOG(Log::WARN, "possible protocol error, two commits from one token, rejecting");
            rej();
            return;
        }

        m_committed = true;

        bool canActivate = m_serial && g_pSeatManager->serialValid(g_pSeatManager->seatResourceForClient(m_resource->client()), m_serial);

        if (canActivate && m_hasSurface) {
            const auto SURF        = m_surface.lock();
            const auto TOKENCLIENT = m_resource->client();
            const bool FOCUSMATCH  = (g_pSeatManager->m_state.keyboardFocusResource && g_pSeatManager->m_state.keyboardFocusResource->client() == TOKENCLIENT) ||
                (g_pSeatManager->m_state.pointerFocusResource && g_pSeatManager->m_state.pointerFocusResource->client() == TOKENCLIENT) ||
                (g_pSeatManager->m_state.touchFocusResource && g_pSeatManager->m_state.touchFocusResource->client() == TOKENCLIENT);

            if (!SURF || SURF->client() != TOKENCLIENT || !FOCUSMATCH)
                canActivate = false;
        }

        // send done with a new token
        const auto& TOKEN =
            PROTO::activation->m_sentTokens.emplace_back(makeUnique<CHyprlandActivationToken>(m_resource->client(), canActivate, g_pSeatManager->m_state.lastUserInputGen));

        LOG(Log::DEBUG, "assigned new xdg-activation token {}", TOKEN->token());

        if (!canActivate)
            LOG(Log::DEBUG, "new xdg activation token {} has no activation rights, will be urgent-only", TOKEN->token());

        m_resource->sendDone(TOKEN->token().c_str());
        PROTO::activation->cleanupTokens();
    });
}

bool CXDGActivationToken::good() {
    return m_resource->resource();
}

CXDGActivationProtocol::CXDGActivationProtocol(const wl_interface* iface, const int& ver, const std::string& name) : IWaylandProtocol(iface, ver, name) {
    ;
}

void CXDGActivationProtocol::bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id) {
    const auto RESOURCE = m_managers.emplace_back(makeUnique<CXdgActivationV1>(client, ver, id)).get();
    RESOURCE->setOnDestroy([this](CXdgActivationV1* p) { this->onManagerResourceDestroy(p->resource()); });

    RESOURCE->setDestroy([this](CXdgActivationV1* pMgr) { this->onManagerResourceDestroy(pMgr->resource()); });
    RESOURCE->setGetActivationToken([this](CXdgActivationV1* pMgr, uint32_t id) { this->onGetToken(pMgr, id); });
    RESOURCE->setActivate([this](CXdgActivationV1* pMgr, const char* token, wl_resource* surface) {
        auto TOKEN = std::ranges::find_if(m_sentTokens, [token](const auto& t) { return t->token() == token; });

        if UNLIKELY (TOKEN == m_sentTokens.end()) {
            LOG(Log::WARN, "activate event for non-existent token {}??", token);
            return;
        }

        bool             canActivate    = (*TOKEN)->canActivate();
        const auto       EXPIRES_AT     = (*TOKEN)->expiresAt();
        const auto       MINTED_GEN     = (*TOKEN)->mintedInputGen();
        const wl_client* MINTING_CLIENT = (*TOKEN)->client();

        // remove token. It's been now spent.
        m_sentTokens.erase(TOKEN);

        SP<CWLSurfaceResource> surf    = CWLSurfaceResource::fromResource(surface);
        const auto             PWINDOW = Desktop::viewState()->query().type(Desktop::View::VIEW_TYPE_WINDOW).surface(surf).runWindow();

        if UNLIKELY (!PWINDOW) {
            LOG(Log::WARN, "activate event for non-window or gone surface with token {}, ignoring", token);
            return;
        }

        if (std::chrono::steady_clock::now() > EXPIRES_AT) {
            LOG(Log::DEBUG, "xdg-activation token {} expired, downgrading to urgent", token);
            canActivate = false;
        } else if (canActivate && g_pSeatManager->m_state.lastUserInputGen > MINTED_GEN && g_pSeatManager->m_state.lastUserInputClient != MINTING_CLIENT &&
                   g_pSeatManager->m_state.lastUserInputClient != surf->client()) {
            LOG(Log::DEBUG, "xdg-activation token {} superseded by user input in another client, downgrading to urgent", token);
            canActivate = false;
        }

        if (canActivate)
            PWINDOW->activate();
        else
            PWINDOW->markUrgent();
    });
}

void CXDGActivationProtocol::cleanupTokens() {
    if (m_sentTokens.empty())
        return;

    // Called after each insertion, so only the newest token's client can exceed its limit.
    const auto CLIENT = m_sentTokens.back()->client();
    size_t     count  = std::ranges::count_if(m_sentTokens, [CLIENT](const auto& token) { return token->client() == CLIENT; });

    std::erase_if(m_sentTokens, [CLIENT, &count](const auto& token) {
        if (token->client() != CLIENT || count <= MAX_TOKENS_PER_CLIENT)
            return false;

        --count;
        return true;
    });

    if (m_sentTokens.size() > MAX_TOKENS_IN_CACHE)
        m_sentTokens.erase(m_sentTokens.begin(), m_sentTokens.begin() + (m_sentTokens.size() - MAX_TOKENS_IN_CACHE));
}

void CXDGActivationProtocol::onManagerResourceDestroy(wl_resource* res) {
    std::erase_if(m_managers, [&](const auto& other) { return other->resource() == res; });
}

void CXDGActivationProtocol::destroyToken(CXDGActivationToken* token) {
    std::erase_if(m_tokens, [&](const auto& other) { return other.get() == token; });
}

void CXDGActivationProtocol::onGetToken(CXdgActivationV1* pMgr, uint32_t id) {
    const auto CLIENT   = pMgr->client();
    const auto RESOURCE = m_tokens.emplace_back(makeUnique<CXDGActivationToken>(makeShared<CXdgActivationTokenV1>(CLIENT, pMgr->version(), id))).get();

    if UNLIKELY (!RESOURCE->good()) {
        pMgr->noMemory();
        m_tokens.pop_back();
        return;
    }
}
