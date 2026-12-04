#pragma once

#include <vector>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include "WaylandProtocol.hpp"
#include "xdg-activation-v1.hpp"
#include "../macros/Class.hpp"
#include "../state/workspace/Target.hpp"

class CWLSurfaceResource;

struct SPendingActivation {
    WP<CWLSurfaceResource>                   surface;
    bool                                     canActivate = false;
    std::chrono::steady_clock::time_point    expiresAt;
    std::optional<State::Workspace::STarget> workspaceTarget;
};

class CHyprlandActivationToken {
  public:
    CHyprlandActivationToken(wl_client* client, bool canActivate, uint64_t mintedInputGen, std::optional<State::Workspace::STarget> workspaceTarget);
    ~CHyprlandActivationToken();

    NON_MOVABLE(CHyprlandActivationToken);

    bool                                            canActivate() const;
    const std::string&                              token() const;
    wl_client*                                      client() const;
    std::chrono::steady_clock::time_point           expiresAt() const;
    uint64_t                                        mintedInputGen() const;
    const std::optional<State::Workspace::STarget>& workspaceTarget() const;

  private:
    std::string                              m_token;
    bool                                     m_canActivate = false;
    wl_client*                               m_client      = nullptr; // READ-ONLY: can be dead
    std::chrono::steady_clock::time_point    m_expiresAt;
    uint64_t                                 m_mintedInputGen = 0;
    std::optional<State::Workspace::STarget> m_workspaceTarget;
};

class CXDGActivationToken {
  public:
    CXDGActivationToken(SP<CXdgActivationTokenV1> resource_);

    bool good();

  private:
    SP<CXdgActivationTokenV1> m_resource;

    uint32_t                  m_serial = 0;
    std::string               m_appID  = "";
    WP<CWLSurfaceResource>    m_surface;
    bool                      m_hasSurface = false;
    bool                      m_committed  = false;

    friend class CXDGActivationProtocol;
};

class CXDGActivationProtocol : public IWaylandProtocol {
  public:
    CXDGActivationProtocol(const wl_interface* iface, const int& ver, const std::string& name);

    virtual void                      bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id);
    std::optional<SPendingActivation> takePendingActivation(SP<CWLSurfaceResource> surface);

  private:
    void onManagerResourceDestroy(wl_resource* res);
    void destroyToken(CXDGActivationToken* pointer);
    void onGetToken(CXdgActivationV1* pMgr, uint32_t id);

    // enforces per-client and global token cache limits
    void cleanupTokens();

    // tokens sent to apps
    std::vector<UP<CHyprlandActivationToken>> m_sentTokens;
    std::vector<SPendingActivation>           m_pendingActivations;

    //
    std::vector<UP<CXdgActivationV1>>    m_managers;
    std::vector<UP<CXDGActivationToken>> m_tokens;

    friend class CXDGActivationToken;
};

namespace PROTO {
    inline UP<CXDGActivationProtocol> activation;
};
