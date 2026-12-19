#ifndef ALLOW_INCLUDES
#define ALLOW_INCLUDES
#extension GL_ARB_shading_language_include : enable
#endif
#if USE_CM
#include "cm_helpers.glsl"
#endif
#if USE_GRADIENT
#include "gradient.glsl"
#endif
#include "rounding.glsl"

#if USE_MIRROR
vec4[2]
#else
vec4
#endif
    getBorder(vec2 v_texcoord, float alpha, vec2 fullSizeUntransformed, vec4 radiiOuter, float thick, vec4 radii, float roundingPower, vec2 topLeft, vec2 fullSize
#if USE_GRADIENT
              ,
              int gradientLength, vec4 gradient[10], float angle, int gradient2Length, vec4 gradient2[10], float angle2, float gradientLerp, vec4 gradientUV, vec4 gradient2UV
#else
              ,
              vec4 solidColor
#endif
#if USE_CM
              ,
              int sourceTF, int targetTF, mat3 convertMatrix, vec2 srcTFRange, vec2 dstTFRange
#if USE_ICC
              ,
              highp sampler3D iccLut3D, float iccLutSize
#else
#if USE_TONEMAP || USE_SDR_MOD
              ,
              mat3 targetPrimariesXYZ
#endif
#if USE_TONEMAP
              ,
              float maxLuminance, float dstMaxLuminance, float dstRefLuminance, int tonemapMode
#endif
#if USE_SDR_MOD
              ,
              float sdrSaturation, float sdrBrightnessMultiplier
#endif
#endif
#endif
    ) {
    vec2 pixCoord         = vec2(gl_FragCoord);
    vec2 pixCoordOuter    = pixCoord;
    vec2 originalPixCoord = v_texcoord;
    originalPixCoord *= fullSizeUntransformed;
    float additionalAlpha = 1.0;

    vec4  pixColor = vec4(1.0, 1.0, 1.0, 1.0);

    bool  done = false;

    pixCoord -= topLeft + fullSize * 0.5;
    float radius      = cornerRadius(radii, pixCoord);
    float radiusOuter = cornerRadius(radiiOuter, pixCoord);
    pixCoord *= vec2(lessThan(pixCoord, vec2(0.0))) * -2.0 + 1.0;
    pixCoordOuter = pixCoord;
    pixCoord -= fullSize * 0.5 - radius;
    pixCoordOuter -= fullSize * 0.5 - radiusOuter;

    // center the pixels don't make it top-left
    pixCoord += vec2(1.0, 1.0) / fullSize;
    pixCoordOuter += vec2(1.0, 1.0) / fullSize;

#if USE_ROUNDING
    if (min(pixCoord.x, pixCoord.y) > 0.0 && radius > 0.0) {
        float dist = distanceWithRounding(pixCoord, roundingPower);
        float h    = (thick / 2.0);

        if (dist < radius - h) {
            // lower
            float normalized = smoothstep(0.0, 1.0, (dist - radius + thick + SMOOTHING_CONSTANT) / (SMOOTHING_CONSTANT * 2.0));
            additionalAlpha *= normalized;
            done = true;
        } else if (min(pixCoordOuter.x, pixCoordOuter.y) > 0.0) {
            // higher
            float distOuter  = distanceWithRounding(pixCoordOuter, roundingPower);
            float normalized = 1.0 - smoothstep(0.0, 1.0, (distOuter - radiusOuter + SMOOTHING_CONSTANT) / (SMOOTHING_CONSTANT * 2.0));
            additionalAlpha *= normalized;
            done = true;
        } else {
            float distOuter = distanceWithRounding(max(pixCoordOuter, vec2(0.0)), roundingPower);
            if (distOuter < radiusOuter - h) {
                additionalAlpha = 1.0;
                done            = true;
            }
        }
    }
#endif

    // now check for other shit
    if (!done) {
        vec2  edgeDist = min(originalPixCoord, fullSizeUntransformed - originalPixCoord);
        float smallest = min(edgeDist.x, edgeDist.y);

        if (smallest > thick)
            discard;
    }

    if (additionalAlpha == 0.0)
        discard;

#if USE_GRADIENT
    pixColor = getColorForCoord(gradientUV.xy + v_texcoord * gradientUV.zw, gradient2UV.xy + v_texcoord * gradient2UV.zw, gradientLength, gradient, angle, gradient2Length,
                                gradient2, angle2, gradientLerp);
#else
    pixColor = solidColor;
#endif
    pixColor.rgb *= pixColor[3];

#if USE_CM
    return doColorManagement(pixColor, alpha * additionalAlpha, sourceTF, targetTF, convertMatrix, srcTFRange, dstTFRange, 0.0
#if USE_ICC
                             ,
                             iccLut3D, iccLutSize
#else
#if USE_TONEMAP || USE_SDR_MOD
                             ,
                             targetPrimariesXYZ
#endif
#if USE_TONEMAP
                             ,
                             maxLuminance, dstMaxLuminance, dstRefLuminance, tonemapMode
#endif
#if USE_SDR_MOD
                             ,
                             sdrSaturation, sdrBrightnessMultiplier
#endif
#endif
    );
#endif

#if USE_MIRROR
    vec4[2] pixColors;
    pixColors[0] = pixColor * alpha * additionalAlpha;
    pixColors[1] = pixColors[0];
    return pixColors;
#else
    pixColor *= alpha * additionalAlpha;
    return pixColor;
#endif
}
