#include "Kawase.hpp"

#include "../../OpenGL.hpp"
#include "../../Renderer.hpp"
#include "../../../config/ConfigValue.hpp"

#include <algorithm>
#include <utility>

using namespace Render;
using namespace Render::GL;
using namespace NColorManagement;

static SCMSettings blurIntermediateCMSettings(CRenderContext& ctx, bool toIntermediate) {
    const auto WORKBUFFER   = g_pHyprRenderer->workBufferImageDescription(ctx);
    const auto INTERMEDIATE = getDefaultImageDescription();

    auto       settings = toIntermediate ? g_pHyprRenderer->getCMSettings(ctx, WORKBUFFER, INTERMEDIATE) : g_pHyprRenderer->getCMSettings(ctx, INTERMEDIATE, WORKBUFFER);
    auto&      range    = toIntermediate ? settings.dstTFRange : settings.srcTFRange;
    range.max           = std::max(range.max, sc<float>(WORKBUFFER->value().luminances.max));
    return settings;
}

CDualKawaseBlurProvider::CDualKawaseBlurProvider(CHyprOpenGLImpl& impl) : CDualKawaseBlurProvider(impl, makeUnique<CDefaultBlurMaterial>()) {
    ;
}

CDualKawaseBlurProvider::CDualKawaseBlurProvider(CHyprOpenGLImpl& impl, UP<IGLBlurMaterial> material) : m_impl(impl), m_material(std::move(material)) {
    RASSERT(m_material, "Cannot create a dual Kawase blur provider without a material");
    ;
}

eBlurType CDualKawaseBlurProvider::type() const noexcept {
    return m_material->type();
}

bool CDualKawaseBlurProvider::isAnimated(CRenderContext& ctx) const noexcept {
    return m_material->isAnimated(ctx);
}

bool CDualKawaseBlurProvider::requiresLiveBlur() const noexcept {
    return m_material->requirements().liveBlur;
}

float Render::GL::dualKawaseDamageRadius(int64_t size, int64_t passes) {
    const auto blurPasses       = std::clamp(passes, sc<int64_t>(1), sc<int64_t>(8));
    const auto accumulatedScale = (1 << blurPasses) - 1;
    return 2.F * std::max(size, sc<int64_t>(1)) * accumulatedScale;
}

void CDualKawaseBlurProvider::expandDamage(CRegion& damage, float multiplier) const {
    damage.expand(damageRadius() * multiplier);
}

float CDualKawaseBlurProvider::damageRadius() const {
    static auto PBLURSIZE   = CConfigValue<Config::INTEGER>("decoration:blur:size");
    static auto PBLURPASSES = CConfigValue<Config::INTEGER>("decoration:blur:passes");

    const auto  passes       = m_material->blurPasses(*PBLURPASSES);
    const float kawaseRadius = passes > 0 ? dualKawaseDamageRadius(m_material->blurSizeForDamage(*PBLURSIZE), passes) : 0.F;
    return kawaseRadius + m_material->sampleRadius();
}

float CDualKawaseBlurProvider::damageRadius(const CRenderContext& ctx) const {
    static auto PBLURSIZE   = CConfigValue<Config::INTEGER>("decoration:blur:size");
    static auto PBLURPASSES = CConfigValue<Config::INTEGER>("decoration:blur:passes");

    const auto  passes       = m_material->blurPasses(ctx, *PBLURPASSES);
    const float kawaseRadius = passes > 0 ? dualKawaseDamageRadius(m_material->blurSizeForDamage(ctx, *PBLURSIZE), passes) : 0.F;
    return kawaseRadius + m_material->sampleRadius(ctx);
}

SP<CGLFramebuffer> CDualKawaseBlurProvider::blurGL(CRenderContext& ctx, SP<CGLFramebuffer> source, float strength, const CRegion& originalDamage, const SBlurContext& context) {
    TRACY_GPU_ZONE("RenderBlurFramebufferWithDamage");
    auto&             m_renderData = ctx.m_data;

    const auto        BLENDBEFORE = m_impl.m_blend;
    const CScopeGuard restoreBlend([&] { m_impl.blend(BLENDBEFORE); });
    m_impl.blend(false);
    m_impl.setCapStatus(GL_STENCIL_TEST, false);

    CBox                       MONITORBOX = {0, 0, m_renderData.pMonitor->m_transformedSize.x, m_renderData.pMonitor->m_transformedSize.y};

    const auto&                glMatrix = g_pHyprRenderer->projectBoxToTarget(ctx, MONITORBOX);

    static auto                PBLURSIZE             = CConfigValue<Config::INTEGER>("decoration:blur:size");
    static auto                PBLURPASSES           = CConfigValue<Config::INTEGER>("decoration:blur:passes");
    static auto                PBLURVIBRANCY         = CConfigValue<Config::FLOAT>("decoration:blur:vibrancy");
    static auto                PBLURVIBRANCYDARKNESS = CConfigValue<Config::FLOAT>("decoration:blur:vibrancy_darkness");

    const auto                 BLUR_PASSES = m_material->blurPasses(ctx, *PBLURPASSES);

    CRegion                    outputDamage{originalDamage};

    const SBlurMaterialContext materialContext{
        .blurContext  = context,
        .outputDamage = outputDamage,
        .strength     = strength,
    };
    m_material->prepareForFrame(ctx, materialContext);

    CRegion workingDamage{outputDamage};
    workingDamage.expand(damageRadius(ctx));

    const auto MATERIAL_REQUIREMENTS   = m_material->requirements();
    const bool REQUIRES_PREPARED_INPUT = MATERIAL_REQUIREMENTS.preparedInput;
    const bool RAW_BACKDROP            = MATERIAL_REQUIREMENTS.rawBackdrop;

    const auto PMIRRORFB     = dynamicPointerCast<CGLFramebuffer>(g_pHyprRenderer->getWorkBuffer(ctx));
    const auto PMIRRORSWAPFB = dynamicPointerCast<CGLFramebuffer>(g_pHyprRenderer->getWorkBuffer(ctx));
    if (!PMIRRORFB || !PMIRRORSWAPFB)
        return nullptr;

    const auto PPREPAREDFB = REQUIRES_PREPARED_INPUT ? dynamicPointerCast<CGLFramebuffer>(g_pHyprRenderer->getWorkBuffer(ctx)) : PMIRRORSWAPFB;
    if (!PPREPAREDFB)
        return nullptr;

    auto       currentRenderToFB = PMIRRORFB;
    const bool skipCM            = !m_impl.m_cmSupported || !g_pHyprRenderer->workBufferImageDescription(ctx)->needsCM(getDefaultImageDescription());
    const bool skipPrepare       = RAW_BACKDROP && skipCM && !REQUIRES_PREPARED_INPUT;
    // Single-pass blur needs its paired upsample so low-frost refraction doesn't sample raw half-res.
    const bool halfResFinish = RAW_BACKDROP && BLUR_PASSES >= 2;

    // Begin with base color adjustments - global brightness and contrast.
    // Raw-backdrop materials (e.g. Liquid Glass) own their tone/contrast and can skip
    // blurprepare completely whenever no color-management conversion is needed.
    if (skipPrepare) {
        currentRenderToFB = source;
    } else {
        static auto PBLURCONTRAST   = CConfigValue<Config::FLOAT>("decoration:blur:contrast");
        static auto PBLURBRIGHTNESS = CConfigValue<Config::FLOAT>("decoration:blur:brightness");

        PPREPAREDFB->bind();
        PPREPAREDFB->clearAfterInvalidation();

        m_impl.setActiveTexture(GL_TEXTURE0);

        auto currentTex = source->getTexture();

        currentTex->bind();
        currentTex->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);

        WP<CShader> shader;

        if (!skipCM) {
            const auto settings = blurIntermediateCMSettings(ctx, /* toIntermediate */ true);
            shader              = m_impl.useShader(m_impl.getShaderVariant(SH_FRAG_BLURPREPARE, SH_FEAT_CM, settings.sourceTF, settings.targetTF));

            m_impl.passCMUniforms(shader, g_pHyprRenderer->workBufferImageDescription(ctx), getDefaultImageDescription(), false, -1.F, -1, settings);
            shader->setUniformFloat(SHADER_SDR_SATURATION,
                                    m_renderData.pMonitor->m_sdrSaturation > 0 &&
                                            g_pHyprRenderer->workBufferImageDescription(ctx)->value().transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ ?
                                        m_renderData.pMonitor->m_sdrSaturation :
                                        1.0f);
            shader->setUniformFloat(SHADER_SDR_BRIGHTNESS,
                                    m_renderData.pMonitor->m_sdrBrightness > 0 &&
                                            g_pHyprRenderer->workBufferImageDescription(ctx)->value().transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ ?
                                        m_renderData.pMonitor->m_sdrBrightness :
                                        1.0f);
        } else
            shader = m_impl.useShader(m_impl.getShaderVariant(SH_FRAG_BLURPREPARE));

        shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, glMatrix.getMatrix());
        shader->setUniformFloat(SHADER_CONTRAST, RAW_BACKDROP ? 1.0F : *PBLURCONTRAST);
        shader->setUniformFloat(SHADER_BRIGHTNESS, RAW_BACKDROP ? 1.0F : *PBLURBRIGHTNESS);
        shader->setUniformInt(SHADER_TEX, 0);

        glBindVertexArray(shader->getUniformLocation(SHADER_SHADER_VAO));

        if (!workingDamage.empty()) {
            workingDamage.forEachRect([this, &ctx](const auto& RECT) {
                m_impl.scissor(ctx, &RECT, false);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            });
        }

        glBindVertexArray(0);
        currentRenderToFB = PPREPAREDFB;
    }

    auto drawPass = [&](WP<CShader> shader, ePreparedFragmentShader frag, CRegion* passDamage) {
        if (currentRenderToFB == PMIRRORFB)
            PMIRRORSWAPFB->bind();
        else
            PMIRRORFB->bind();

        m_impl.setActiveTexture(GL_TEXTURE0);

        auto currentTex = currentRenderToFB->getTexture();

        currentTex->bind();
        currentTex->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);

        shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, glMatrix.getMatrix());
        shader->setUniformFloat(SHADER_RADIUS, m_material->blurSize(ctx, *PBLURSIZE, strength));
        if (frag == SH_FRAG_BLUR1) {
            shader->setUniformFloat2(SHADER_HALFPIXEL, 0.5f / (m_renderData.pMonitor->m_transformedSize.x / 2.f), 0.5f / (m_renderData.pMonitor->m_transformedSize.y / 2.f));
            shader->setUniformInt(SHADER_PASSES, BLUR_PASSES);
            shader->setUniformFloat(SHADER_VIBRANCY, RAW_BACKDROP ? 0.0F : *PBLURVIBRANCY);
            shader->setUniformFloat(SHADER_VIBRANCY_DARKNESS, RAW_BACKDROP ? 0.0F : *PBLURVIBRANCYDARKNESS);
        } else
            shader->setUniformFloat2(SHADER_HALFPIXEL, 0.5f / (m_renderData.pMonitor->m_transformedSize.x * 2.f), 0.5f / (m_renderData.pMonitor->m_transformedSize.y * 2.f));
        shader->setUniformInt(SHADER_TEX, 0);

        glBindVertexArray(shader->getUniformLocation(SHADER_SHADER_VAO));

        if (!passDamage->empty()) {
            passDamage->forEachRect([this, &ctx](const auto& RECT) {
                m_impl.scissor(ctx, &RECT, false);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            });
        }

        glBindVertexArray(0);

        if (currentRenderToFB != PMIRRORFB)
            currentRenderToFB = PMIRRORFB;
        else
            currentRenderToFB = PMIRRORSWAPFB;
    };

    if (BLUR_PASSES > 0) {
        PMIRRORFB->bind();
        PMIRRORFB->clearAfterInvalidation();
        if (skipPrepare) {
            PMIRRORSWAPFB->bind();
            PMIRRORSWAPFB->clearAfterInvalidation();
        }

        CRegion tempDamage{workingDamage};

        auto    shader = m_impl.useShader(m_impl.getShaderVariant(SH_FRAG_BLUR1));
        for (auto i = 1; i <= BLUR_PASSES; ++i) {
            tempDamage = workingDamage.copy().scale(1.f / (1 << i));
            drawPass(shader, SH_FRAG_BLUR1, &tempDamage);
        }

        const auto minUpPass = halfResFinish ? 1 : 0;
        if (BLUR_PASSES - 1 >= minUpPass) {
            shader = m_impl.useShader(m_impl.getShaderVariant(SH_FRAG_BLUR2));
            for (auto i = BLUR_PASSES - 1; i >= minUpPass; --i) {
                tempDamage = workingDamage.copy().scale(1.f / (1 << i));
                drawPass(shader, SH_FRAG_BLUR2, &tempDamage);
            }
        }
    }

    {
        static auto PBLURNOISE      = CConfigValue<Config::FLOAT>("decoration:blur:noise");
        static auto PBLURBRIGHTNESS = CConfigValue<Config::FLOAT>("decoration:blur:brightness");

        if (currentRenderToFB == PMIRRORFB) {
            PMIRRORSWAPFB->bind();
            if (BLUR_PASSES <= 0)
                PMIRRORSWAPFB->clearAfterInvalidation();
        } else {
            PMIRRORFB->bind();
            if (BLUR_PASSES <= 0)
                PMIRRORFB->clearAfterInvalidation();
        }

        m_impl.setActiveTexture(GL_TEXTURE0);

        auto currentTex = currentRenderToFB->getTexture();

        currentTex->bind();
        currentTex->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);

        if (REQUIRES_PREPARED_INPUT) {
            m_impl.setActiveTexture(GL_TEXTURE1);
            auto preparedTex = PPREPAREDFB->getTexture();
            preparedTex->bind();
            preparedTex->setTexParameter(GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            m_impl.setActiveTexture(GL_TEXTURE0);
        }

        WP<CShader> shader;
        if (!skipCM) {
            const auto settings = blurIntermediateCMSettings(ctx, /* toIntermediate */ false);
            shader              = m_impl.useShader(m_impl.getShaderVariant(MATERIAL_REQUIREMENTS.finishFragment, SH_FEAT_CM, settings.sourceTF, settings.targetTF));

            m_impl.passCMUniforms(shader, getDefaultImageDescription(), g_pHyprRenderer->workBufferImageDescription(ctx), false, -1.F, -1, settings);
            shader->setUniformFloat(SHADER_SDR_SATURATION,
                                    m_renderData.pMonitor->m_sdrSaturation > 0 &&
                                            g_pHyprRenderer->workBufferImageDescription(ctx)->value().transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ ?
                                        m_renderData.pMonitor->m_sdrSaturation :
                                        1.0f);
            shader->setUniformFloat(SHADER_SDR_BRIGHTNESS,
                                    m_renderData.pMonitor->m_sdrBrightness > 0 &&
                                            g_pHyprRenderer->workBufferImageDescription(ctx)->value().transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ ?
                                        m_renderData.pMonitor->m_sdrBrightness :
                                        1.0f);
        } else
            shader = m_impl.useShader(m_impl.getShaderVariant(MATERIAL_REQUIREMENTS.finishFragment));

        shader->setUniformMatrix3fv(SHADER_PROJ, 1, GL_TRUE, glMatrix.getMatrix());
        shader->setUniformFloat(SHADER_NOISE, RAW_BACKDROP ? 0.0F : *PBLURNOISE);
        shader->setUniformFloat(SHADER_BRIGHTNESS, RAW_BACKDROP ? 1.0F : *PBLURBRIGHTNESS);
        shader->setUniformInt(SHADER_TEX, 0);
        if (REQUIRES_PREPARED_INPUT)
            shader->setUniformInt(SHADER_SHARP_TEX, 1);
        if (RAW_BACKDROP)
            shader->setUniformFloat(SHADER_LIQUID_UV_SCALE, halfResFinish ? 0.5F : 1.0F);
        m_material->bindFinish(ctx, shader, materialContext);

        glBindVertexArray(shader->getUniformLocation(SHADER_SHADER_VAO));

        if (!outputDamage.empty()) {
            outputDamage.forEachRect([this, &ctx](const auto& RECT) {
                m_impl.scissor(ctx, &RECT, false /* this region is already transformed */);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            });
        }

        glBindVertexArray(0);

        if (currentRenderToFB != PMIRRORFB)
            currentRenderToFB = PMIRRORFB;
        else
            currentRenderToFB = PMIRRORSWAPFB;
    }

    PMIRRORFB->getTexture()->unbind();
    return currentRenderToFB;
}
