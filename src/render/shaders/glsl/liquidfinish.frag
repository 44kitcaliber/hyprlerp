#version 300 es
#define ALLOW_INCLUDES
#extension GL_ARB_shading_language_include : enable

precision highp float;

in vec2           v_texcoord;
uniform sampler2D tex;
uniform sampler2D liquidSdf;

uniform vec4      liquidSdfRect;
uniform vec4      liquidShapeExtent;
uniform float     liquidShapeRadius;
uniform float     liquidBezel;
uniform float     liquidThickness;
uniform float     liquidDispersion;
uniform float     liquidTint;
uniform vec3      liquidTintColor;
uniform float     liquidSaturation;
uniform float     liquidDark;
uniform float     liquidRim;
uniform float     liquidSplay;
uniform float     liquidUvScale;
uniform float     liquidPxScale;
uniform float     liquidGrain;
uniform float     liquidStrength;
uniform vec2      liquidLightDir;
uniform vec3      liquidPointer;
uniform float     noise;
uniform float     brightness;

#include "defines.h"
#if USE_CM
const int sourceTF = SOURCE_TF;
const int targetTF = TARGET_TF;
#include "CM.glsl"
#endif

#include "blurFinish.glsl"

layout(location = 0) out vec4 fragColor;

const vec3  rimCol       = vec3(0.98, 0.99, 1.0);
const vec2  defaultLight = vec2(-0.70710678, -0.70710678);
const float glassEta     = 1.0 / 1.52;
// Paired with liquidSampleRadius() in Liquid.cpp: max |rd.xy / -rd.z| (~0.735 at slope=4, IOR=1.52) * 1.35 ~= 1.0.
const float opticalScale = 1.35;

float liquidHash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 tintColor(vec3 col, float tintAmount) {
    float l = dot(col, vec3(0.2126, 0.7152, 0.0722));
    return mix(mix(vec3(l), col, liquidSaturation), liquidTintColor, tintAmount);
}

vec4 tinted(vec4 c) {
    vec3 col = tintColor(c.rgb / max(c.a, 1e-3), liquidTint);
    return vec4(clamp(col, 0.0, 1.0) * c.a, c.a);
}

vec2 refractedUV(vec2 baseUV, vec2 dp, vec2 dx, vec2 dy, vec2 uvMin, vec2 uvMax) {
    return clamp(baseUV + dp.x * dx + dp.y * dy, uvMin, uvMax);
}

vec4 liquidEffect() {
    float uvScale = liquidUvScale > 0.0 ? liquidUvScale : 1.0;
    float pxScale = liquidPxScale > 0.0 ? liquidPxScale : 1.0;
    vec2  baseUV  = v_texcoord * uvScale;
    vec2  dx      = dFdx(baseUV);
    vec2  dy      = dFdy(baseUV);
    vec2  uvPad   = max(1.5 * (abs(dx) + abs(dy)), vec2(0.001));
    vec2  uvMin   = uvPad;
    vec2  uvMax   = vec2(uvScale) - uvPad;
    vec2  safeUV  = clamp(baseUV, uvMin, uvMax);

    float tS = 0.0;
    float t  = 0.0;
    vec2  g  = vec2(0.0);

    if (liquidSdfRect.z > 0.0 && liquidSdfRect.w > 0.0) {
        vec2 sdfUV = (gl_FragCoord.xy - liquidSdfRect.xy) / liquidSdfRect.zw;
        if (sdfUV.x < 0.0 || sdfUV.y < 0.0 || sdfUV.x > 1.0 || sdfUV.y > 1.0)
            return tinted(texture(tex, safeUV));

        vec4 dist = textureLod(liquidSdf, sdfUV, 0.0);
        tS        = dist.r;
        t         = dist.g;
        if (t <= 0.0 && tS <= 0.02)
            return tinted(texture(tex, safeUV));

        g = length(dist.ba) > 1e-4 ? normalize(dist.ba) : vec2(0.0);
    } else if (liquidShapeExtent.z > 0.0 && liquidShapeExtent.w > 0.0) {
        vec2  halfSz = 0.5 * liquidShapeExtent.zw;
        vec2  center = liquidShapeExtent.xy + halfSz;
        float r      = clamp(liquidShapeRadius, 0.0, min(halfSz.x, halfSz.y));
        vec2  p      = gl_FragCoord.xy - center;
        vec2  b      = max(halfSz - vec2(r), vec2(0.0));
        vec2  q      = abs(p) - b;
        float sd     = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
        t            = -sd;
        if (t <= 0.0)
            return tinted(texture(tex, safeUV));

        vec2 sgn = vec2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
        if (q.x > 0.0 && q.y > 0.0) {
            tS = t;
            g  = sgn * normalize(q);
        } else {
            float k  = clamp(liquidBezel * 0.4, 4.0 * pxScale, 12.0 * pxScale);
            float h  = clamp(0.5 + 0.5 * (q.x - q.y) / k, 0.0, 1.0);
            float sm = mix(q.y, q.x, h) + k * h * (1.0 - h);
            tS       = max(r - sm, 0.0);
            g        = normalize(vec2(h * sgn.x, (1.0 - h) * sgn.y));
        }
    } else {
        return tinted(texture(tex, safeUV));
    }

    float strength = clamp(liquidStrength, 0.0, 1.0);
    float bz       = max(liquidBezel, 1.0);
    float u        = clamp(tS / bz, 0.0, 1.0);
    float om       = 1.0 - u;
    // C2-continuous circular lens dome slope: strong edge lensing that glides smoothly into the flat center.
    float slope    = min((om * sqrt(om)) / sqrt(max(u * (2.0 - u), 1e-4)), 4.0);
    vec3  n        = normalize(vec3(g * slope, 1.0));
    vec3  rd       = refract(vec3(0.0, 0.0, -1.0), n, glassEta);
    vec2  disp     = (rd.xy / max(-rd.z, 0.30)) * liquidThickness * opticalScale * strength;

    float disperse = clamp(liquidDispersion, 0.0, 0.5) * strength;
    vec4  c;
    if (disperse <= 1e-3 || dot(disp, disp) < 0.25)
        c = texture(tex, refractedUV(baseUV, disp, dx, dy, uvMin, uvMax));
    else {
        // 5-tap energy-conserving spectral dispersion (blue refracts more than red).
        vec3 s0       = texture(tex, refractedUV(baseUV, disp * (1.0 - disperse), dx, dy, uvMin, uvMax)).rgb;
        vec3 s1       = texture(tex, refractedUV(baseUV, disp * (1.0 - 0.5 * disperse), dx, dy, uvMin, uvMax)).rgb;
        vec4 s2       = texture(tex, refractedUV(baseUV, disp, dx, dy, uvMin, uvMax));
        vec3 s3       = texture(tex, refractedUV(baseUV, disp * (1.0 + 0.5 * disperse), dx, dy, uvMin, uvMax)).rgb;
        vec3 s4       = texture(tex, refractedUV(baseUV, disp * (1.0 + disperse), dx, dy, uvMin, uvMax)).rgb;
        vec3 spectral = vec3(
            0.50 * (s0.r + s1.r),
            0.25 * s1.g + 0.50 * s2.g + 0.25 * s3.g,
            0.50 * (s3.b + s4.b)
        );
        c             = vec4(spectral, s2.a);
    }

    vec3  refracted = c.rgb / max(c.a, 1e-3);
    float luma      = dot(refracted, vec3(0.2126, 0.7152, 0.0722));
    vec3  vivid     = mix(vec3(luma), refracted, liquidSaturation);
    float contrast  = mix(1.0 - luma, luma, liquidDark);
    float tintGate  = smoothstep(0.0, 0.05, liquidTint);
    float effTint   = clamp(liquidTint + 0.06 * contrast * tintGate, 0.0, 0.90);
    vec3  col       = mix(vivid, liquidTintColor, effTint);
    col            += mix(0.025, 0.0, liquidDark) * tintGate;

    // Symmetric dual-lobe specular (top-left primary + bottom-right internal reflection) + 360-degree Fresnel rim.
    float rim     = clamp(liquidRim, 0.0, 2.0) * strength;
    float sp      = clamp(liquidSplay, 0.0, 1.0);
    vec2  light   = length(liquidLightDir) > 1e-4 ? normalize(liquidLightDir) : defaultLight;
    float lDot    = dot(g, light);
    float primary = pow(max(lDot, 0.0), mix(4.2, 1.3, sp));
    float opposed = pow(max(-lDot, 0.0), mix(4.8, 1.6, sp)) * mix(0.55, 0.78, sp);
    float dirSpec = primary + opposed;

    // Subtle outer silhouette darkening keeps glass edges crisp on bright backdrops without choking speculars.
    float outerEdge = 1.0 - smoothstep(0.0, max(1.1 * pxScale, 0.85), t);
    float sideDark  = outerEdge * (1.0 - clamp(dirSpec, 0.0, 1.0) * 0.75) * mix(0.22, 0.38, liquidDark);
    col            *= 1.0 - sideDark;

    float fresnel    = pow(1.0 - clamp(n.z, 0.0, 1.0), mix(2.6, 1.7, sp));
    float hairline   = smoothstep(0.0, max(0.55 * pxScale, 0.45), t) * (1.0 - smoothstep(max(0.85 * pxScale, 0.70), max(2.15 * pxScale, 1.55), t));
    float splayDecay = mix(2.2 * pxScale, max(bz * 0.42, 6.0 * pxScale), sp);
    float bevelSplay = exp(-max(t - 0.5 * pxScale, 0.0) / splayDecay) * fresnel;
    float rimMask    = hairline * (mix(0.10, 0.22, sp) + dirSpec * 0.68) + bevelSplay * (0.06 + dirSpec * mix(0.08, 0.55, sp));

    if (liquidPointer.z > 0.5) {
        float pd = length(gl_FragCoord.xy - liquidPointer.xy);
        float pr = 120.0 * pxScale;
        rimMask += exp(-(pd * pd) / (pr * pr)) * (hairline * 0.26 + bevelSplay * 0.10);
    }

    float rimHeadroom = mix(1.0, 0.65, smoothstep(0.72, 0.98, luma));
    vec3  spillRim    = mix(rimCol, clamp(vivid * 1.45 + 0.22, 0.0, 1.0), 0.34);
    float rimAmt      = clamp(rimMask * rim * rimHeadroom, 0.0, 0.90);
    col               = mix(col, spillRim, rimAmt * 0.40) + spillRim * (rimAmt * 0.60) * (1.0 - col * 0.40);

    col += (liquidHash(gl_FragCoord.xy) + liquidHash(gl_FragCoord.xy * 1.7 + 17.0) - 1.0) * liquidGrain;
    return vec4(clamp(col, 0.0, 1.0) * c.a, c.a);
}

void main() {
    vec4 pixColor = liquidEffect();

    fragColor = blurFinish(pixColor, v_texcoord, noise, brightness
#if USE_CM
                           ,
                           sourceTF, targetTF, convertMatrix, srcTFRange, dstTFRange
#endif
    );
}
