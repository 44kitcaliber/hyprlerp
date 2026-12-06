#pragma once

#include <optional>
#include <unordered_map>
#include <vector>
#include "WaylandProtocol.hpp"
#include "lerp-blur-v1.hpp"
#include "../helpers/signal/Signal.hpp"
#include "../render/blur/Provider.hpp"

class CWLSurfaceResource;
class CLerpBlurProtocol;

// lerp-blur-v1 set_material arguments: negative values and a zero-alpha color inherit decoration:lerp_liquid.
// Only the colour/look fields of the result are set; set_lens fills the optics.
Render::SLiquidMaterial decodeMaterial(wl_fixed_t tint, uint32_t tintColor, wl_fixed_t saturation, wl_fixed_t rim, wl_fixed_t grain, wl_fixed_t bezel);
// lerp-blur-v1 set_lens arguments applied onto `m`; returns false for an unknown profile.
bool decodeLens(Render::SLiquidMaterial& m, wl_fixed_t blur, wl_fixed_t thickness, wl_fixed_t dispersion, uint32_t profile);

// Everything a lerp-blur-v1 object asked for up to one wl_surface.commit. It rides the surface's
// state queue so it applies with the buffer of that commit, even when the buffer waits for a fence
// and the client has meanwhile sent the next frame's requests.
struct SLerpBlurCommit {
    bool                             alive    = true; // false: the object was destroyed before this commit
    bool                             disabled = false;
    std::optional<Render::eBlurType> variant;
    Render::eBlurMode                mode     = Render::eBlurMode::BLUR_MODE_NORMAL;
    float                            strength = 1.F;
    std::vector<Render::SBlurShape>  shapes;
    Render::SLiquidMaterial          material;
};

class CLerpBlurSurface {
  public:
    CLerpBlurSurface(SP<CLerpBlurSurfaceV1> resource, SP<CWLSurfaceResource> surface);

    bool good() const;
    void setResource(SP<CLerpBlurSurfaceV1> resource);

  private:
    SP<CLerpBlurSurfaceV1>           m_resource;
    WP<CWLSurfaceResource>           m_surface;

    bool                             m_pendingDisabled = false;
    std::optional<Render::eBlurType> m_pendingVariant;
    Render::eBlurMode                m_pendingMode     = Render::eBlurMode::BLUR_MODE_NORMAL;
    float                            m_pendingStrength = 1.F;
    std::vector<Render::SBlurShape>  m_pendingShapes;
    Render::SLiquidMaterial          m_pendingMaterial;
    bool                             m_pendingDirty    = true;

    Render::SLiquidMaterialReach     m_reach;

    void                             destroy();
    void                             latchPending();
    void                             applyCommitted(const SLerpBlurCommit& state);

    struct {
        CHyprSignalListener surfacePrecommit;
        CHyprSignalListener surfaceCommitted;
        CHyprSignalListener surfaceDestroyed;
    } m_listeners;

    friend class CLerpBlurProtocol;
};

class CLerpBlurProtocol : public IWaylandProtocol {
  public:
    CLerpBlurProtocol(const wl_interface* iface, const int& ver, const std::string& name);

    virtual void bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id);

  private:
    void                                                             destroyManager(CLerpBlurManagerV1* res);
    void                                                             destroyBlur(CLerpBlurSurface* blur);
    void                                                             getBlur(CLerpBlurManagerV1* manager, uint32_t id, SP<CWLSurfaceResource> surface);
    void                                                             updateReach();

    std::vector<UP<CLerpBlurManagerV1>>                              m_managers;
    std::unordered_map<WP<CWLSurfaceResource>, UP<CLerpBlurSurface>> m_blurs;

    friend class CLerpBlurSurface;
};

namespace PROTO {
    inline UP<CLerpBlurProtocol> lerpBlur;
}
