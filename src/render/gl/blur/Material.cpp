#include "Material.hpp"

#include "../../Context.hpp"
#include "../../ShaderLoader.hpp"

#include <algorithm>

using namespace Render;
using namespace Render::GL;

SP<ITexture> Render::GL::materialTexture(const SP<IFramebuffer>& framebuffer) {
    if (!framebuffer || !framebuffer->isAllocated())
        return nullptr;

    const auto texture = framebuffer->getTexture();
    return texture && texture->ok() ? texture : nullptr;
}

bool IGLBlurMaterial::isAnimated(CRenderContext& ctx) const noexcept {
    return false;
}

int64_t IGLBlurMaterial::blurPasses(int64_t passes) const {
    return std::clamp(passes, sc<int64_t>(1), sc<int64_t>(8));
}

int64_t IGLBlurMaterial::blurPasses(const CRenderContext& /*ctx*/, int64_t passes) const {
    return blurPasses(passes);
}

float IGLBlurMaterial::blurSize(int64_t size, float strength) const {
    return sc<float>(size) * strength;
}

float IGLBlurMaterial::blurSize(const CRenderContext& /*ctx*/, int64_t size, float strength) const {
    return blurSize(size, strength);
}

int64_t IGLBlurMaterial::blurPasses(const CRenderContext& ctx, const SBlurContext& /*context*/, int64_t passes) const {
    return blurPasses(ctx, passes);
}

float IGLBlurMaterial::blurSize(const CRenderContext& ctx, const SBlurContext& /*context*/, int64_t size, float strength) const {
    return blurSize(ctx, size, strength);
}

int64_t IGLBlurMaterial::blurSizeForDamage(int64_t size) const {
    return size;
}

int64_t IGLBlurMaterial::blurSizeForDamage(const CRenderContext& /*ctx*/, int64_t size) const {
    return blurSizeForDamage(size);
}

float IGLBlurMaterial::sampleRadius() const {
    return 0.F;
}

float IGLBlurMaterial::sampleRadius(const CRenderContext& /*ctx*/) const {
    return sampleRadius();
}

void IGLBlurMaterial::prepareForFrame(CRenderContext& ctx, const SBlurMaterialContext& context) {
    // Isolated renders may sample live effects, but must not advance or maintain them.
    if (ctx.readOnlyEffects())
        return;

    prepare(ctx, context);
}

void IGLBlurMaterial::prepare(CRenderContext& ctx, const SBlurMaterialContext&) {
    ;
}

void IGLBlurMaterial::bindFinish(CRenderContext& ctx, WP<CShader>, const SBlurMaterialContext&) const {
    ;
}

eBlurType CDefaultBlurMaterial::type() const noexcept {
    return eBlurType::BLUR_DUAL_KAWASE;
}

SBlurMaterialRequirements CDefaultBlurMaterial::requirements() const noexcept {
    return {
        .finishFragment = SH_FRAG_BLURFINISH,
    };
}

int64_t CDefaultBlurMaterial::blurSizeForDamage(int64_t size) const {
    return std::clamp<int64_t>(size, 1, 40);
}
