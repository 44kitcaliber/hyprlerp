#version 300 es
#define ALLOW_INCLUDES
#extension GL_ARB_shading_language_include : enable

precision highp float;

in vec2           v_texcoord;
uniform sampler2D tex;
uniform sampler2D liquidSdf;

uniform vec4      liquidSdfRect;
uniform float     liquidBezel;
uniform float     liquidThickness;
uniform float     liquidDispersion;
uniform float     liquidTint;
uniform vec3      liquidTintColor;
uniform float     liquidSaturation;
uniform float     liquidDark;
uniform float     liquidRim;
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

const vec3  rimCol            = vec3(0.96, 0.98, 1.0);
// LIQUID_BEZEL_SCALE and LIQUID_DISPLACEMENT_SCALE in Liquid.cpp
const float bezelScale        = 1.45;
const float displacementScale = 1.35;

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

vec2 refractedUV(vec2 dp, vec2 dx, vec2 dy) {
    return clamp(v_texcoord + dp.x * dx + dp.y * dy, 0.001, 0.999);
}

vec4 liquidEffect() {
    vec2 dx = dFdx(v_texcoord);
    vec2 dy = dFdy(v_texcoord);

    if (liquidSdfRect.z <= 0.0 || liquidSdfRect.w <= 0.0)
        return tinted(texture(tex, v_texcoord));

    vec2 sdfUV = (gl_FragCoord.xy - liquidSdfRect.xy) / liquidSdfRect.zw;
    if (sdfUV.x < 0.0 || sdfUV.y < 0.0 || sdfUV.x > 1.0 || sdfUV.y > 1.0)
        return tinted(texture(tex, v_texcoord));

    vec2  dist = textureLod(liquidSdf, sdfUV, 0.0).rg;
    float tS   = dist.r;
    float t    = dist.g;
    if (t <= 0.0 && tS <= 0.02)
        return tinted(texture(tex, v_texcoord));

    vec2  texel = 1.0 / vec2(textureSize(liquidSdf, 0));
    float dTL   = textureLod(liquidSdf, sdfUV + vec2(-texel.x, -texel.y), 0.0).r;
    float dT    = textureLod(liquidSdf, sdfUV + vec2(0.0,      -texel.y), 0.0).r;
    float dTR   = textureLod(liquidSdf, sdfUV + vec2( texel.x, -texel.y), 0.0).r;
    float dL    = textureLod(liquidSdf, sdfUV + vec2(-texel.x,  0.0),     0.0).r;
    float dR    = textureLod(liquidSdf, sdfUV + vec2( texel.x,  0.0),     0.0).r;
    float dBL   = textureLod(liquidSdf, sdfUV + vec2(-texel.x,  texel.y), 0.0).r;
    float dB    = textureLod(liquidSdf, sdfUV + vec2(0.0,       texel.y), 0.0).r;
    float dBR   = textureLod(liquidSdf, sdfUV + vec2( texel.x,  texel.y), 0.0).r;
    vec2  grad  = vec2((dTR + 2.0 * dR + dBR) - (dTL + 2.0 * dL + dBL),
                       (dBL + 2.0 * dB + dBR) - (dTL + 2.0 * dT + dTR));
    vec2  g     = length(grad) > 1e-4 ? -normalize(grad) : vec2(0.0);

    float strength = clamp(liquidStrength, 0.0, 1.0);
    float bz       = max(liquidBezel, 1.0) * bezelScale;
    float u        = clamp(tS / bz, 0.0, 1.0);
    float om       = 1.0 - u;
    float slope    = min((om * om * om) / pow(max(1.0 - om * om * om * om, 1e-3), 0.75), 7.0);
    vec3  n        = normalize(vec3(g.x * slope, g.y * slope, 1.0));
    vec3  rd       = refract(vec3(0.0, 0.0, -1.0), n, 1.0 / 1.5);
    vec2  disp     = (rd.xy / max(-rd.z, 0.2)) * liquidThickness * displacementScale * strength;

    float edgeMix  = 1.0 - smoothstep(0.55 * bz, 1.35 * bz, tS);
    float disperse = liquidDispersion * strength * 0.6;
    vec4  c;
    if (edgeMix < 0.02)
        c = texture(tex, refractedUV(disp, dx, dy));
    else {
        float cr = texture(tex, refractedUV(disp * (1.0 + disperse), dx, dy)).r;
        float cg = texture(tex, refractedUV(disp, dx, dy)).g;
        float cb = texture(tex, refractedUV(disp * (1.0 - disperse), dx, dy)).b;
        float ca = texture(tex, refractedUV(vec2(0.0), dx, dy)).a;
        c        = vec4(cr, cg, cb, ca);
    }

    vec3 bgCenter = texture(tex, v_texcoord).rgb;
    vec3 bgWide   = 0.25 * (
        texture(tex, clamp(v_texcoord + 14.0 * dx, 0.001, 0.999)).rgb +
        texture(tex, clamp(v_texcoord - 14.0 * dx, 0.001, 0.999)).rgb +
        texture(tex, clamp(v_texcoord + 14.0 * dy, 0.001, 0.999)).rgb +
        texture(tex, clamp(v_texcoord - 14.0 * dy, 0.001, 0.999)).rgb
    );
    float bgLuma   = dot(mix(bgCenter, bgWide, 0.6), vec3(0.2126, 0.7152, 0.0722));
    float bgBusy   = clamp(length(bgCenter - bgWide) * 2.5, 0.0, 1.0);
    float contrast = mix(1.0 - bgLuma, bgLuma, liquidDark);
    float effTint  = clamp(liquidTint + 0.10 * contrast + 0.04 * bgBusy, 0.0, 0.88);

    vec3 col = tintColor(c.rgb / max(c.a, 1e-3), effTint);
    col += mix(0.055, 0.020, liquidDark);

    float shadowBoost = 1.0 + 0.35 * bgLuma + 0.25 * bgBusy;
    col *= (1.0 - 0.11 * shadowBoost * exp(-tS / 6.0) * clamp(g.y, 0.0, 1.0)) * (1.0 - 0.09 * shadowBoost * exp(-tS / (0.45 * bz)));

    float ndotv   = clamp(n.z, 0.0, 1.0);
    float fresnel = 0.04 + 0.96 * pow(1.0 - ndotv, 5.0);

    float rim         = clamp(liquidRim, 0.0, 2.0) * strength;
    vec2  light       = length(liquidLightDir) > 1e-4 ? normalize(liquidLightDir) : normalize(vec2(-0.55, -0.83));
    float facing      = dot(g, light);
    float spec        = pow(max(facing, 0.0), 1.6) + 0.50 * pow(max(-facing, 0.0), 2.2);
    float edgeHi      = exp(-t / 1.15) * (0.16 + 0.72 * spec + 0.28 * fresnel)
                      + exp(-t / 5.2)  * (0.08 * (0.30 + spec) + 0.14 * fresnel);
    float rimHeadroom = mix(1.0, 0.58, smoothstep(0.65, 0.98, bgLuma));
    vec3  spillRim    = mix(rimCol, clamp(bgWide * 1.35 + 0.15, 0.0, 1.0), 0.22);

    float ptrGlow = 0.0;
    if (liquidPointer.z > 0.5) {
        float pd = length(gl_FragCoord.xy - liquidPointer.xy);
        ptrGlow  = exp(-(pd * pd) / (130.0 * 130.0)) * (exp(-t / 2.4) * 0.42 + fresnel * 0.18);
    }

    col += (edgeHi + ptrGlow) * rim * rimHeadroom * mix(0.85, 1.0, liquidDark) * spillRim;

    float mx = (tS - 0.5 * bz) / (0.2 * bz + 1.0);
    col += exp(-mx * mx) * 0.07 * (0.35 + spec) * rim * rimHeadroom * spillRim;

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
