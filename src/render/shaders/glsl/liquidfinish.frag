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

const vec3  rimCol            = vec3(0.98, 0.99, 1.0);
const vec2  defaultLight      = vec2(-0.70710678, -0.70710678);
// LIQUID_BEZEL_SCALE and LIQUID_DISPLACEMENT_SCALE in Liquid.cpp
const float bezelScale        = 0.75;
const float displacementScale = 0.65;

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

    float tS = 0.0;
    float t  = 0.0;
    vec2  g  = vec2(0.0);

    if (liquidSdfRect.z > 0.0 && liquidSdfRect.w > 0.0) {
        vec2 sdfUV = (gl_FragCoord.xy - liquidSdfRect.xy) / liquidSdfRect.zw;
        if (sdfUV.x < 0.0 || sdfUV.y < 0.0 || sdfUV.x > 1.0 || sdfUV.y > 1.0)
            return tinted(texture(tex, v_texcoord));

        vec4 dist = textureLod(liquidSdf, sdfUV, 0.0);
        tS        = dist.r;
        t         = dist.g;
        if (t <= 0.0 && tS <= 0.02)
            return tinted(texture(tex, v_texcoord));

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
            return tinted(texture(tex, v_texcoord));

        vec2 sgn = vec2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
        if (q.x > 0.0 && q.y > 0.0) {
            tS = t;
            g  = sgn * normalize(q);
        } else {
            float k  = clamp(liquidBezel * 0.4, 4.0, 12.0);
            float h  = clamp(0.5 + 0.5 * (q.x - q.y) / k, 0.0, 1.0);
            float sm = mix(q.y, q.x, h) + k * h * (1.0 - h);
            tS       = max(r - sm, 0.0);
            g        = normalize(vec2(h * sgn.x, (1.0 - h) * sgn.y));
        }
    } else {
        return tinted(texture(tex, v_texcoord));
    }

    float strength = clamp(liquidStrength, 0.0, 1.0);
    float bz       = max(liquidBezel, 1.0) * bezelScale;
    float u        = clamp(tS / bz, 0.0, 1.0);
    float om       = 1.0 - u;
    float om4      = om * om * om * om;
    float slope    = min((om * om * om) / pow(max(1.0 - om4, 1e-3), 0.75), 3.0);
    vec3  n        = normalize(vec3(g.x * slope, g.y * slope, 1.0));
    vec3  rd       = refract(vec3(0.0, 0.0, -1.0), n, 1.0 / 1.5);
    vec2  disp     = (rd.xy / max(-rd.z, 0.35)) * liquidThickness * displacementScale * strength;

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
    float effTint  = clamp(liquidTint + 0.08 * contrast + 0.03 * bgBusy, 0.0, 0.88);

    vec3 col = tintColor(c.rgb / max(c.a, 1e-3), effTint);
    col += mix(0.045, 0.015, liquidDark);

    // Specular edge highlight: peaks on top/bottom faces (|n_y|^3), with crisp 1px outer dark glass silhouette.
    float rim      = clamp(liquidRim, 0.0, 2.0) * strength;
    vec2  light    = length(liquidLightDir) > 1e-4 ? normalize(liquidLightDir) : defaultLight;
    vec2  tilt     = clamp(light - defaultLight, vec2(-0.22), vec2(0.22));
    vec2  specAxis = normalize(vec2(tilt.x * 0.45, -1.0));
    float axisDot  = dot(g, specAxis);
    float ny       = abs(axisDot);
    float topBias  = mix(0.94, 1.0, step(0.0, axisDot));
    float spec     = ny * ny * ny * topBias;

    // Outer 1px grazing dark absorption carves a crisp glass boundary on bright backdrops and circle sides.
    float outerEdge = 1.0 - smoothstep(0.0, 1.15, t);
    float sideDark  = outerEdge * (1.0 - spec * 0.72) * mix(0.28, 0.52, liquidDark);
    col *= 1.0 - sideDark;

    float hairline   = smoothstep(0.0, 0.55, t) * (1.0 - smoothstep(0.95, 2.25, t));
    float bevelGlow  = exp(-max(t - 0.55, 0.0) / 3.4);
    float rimBgBoost = 0.08 * smoothstep(0.35, 0.95, bgLuma);
    float sideHint   = 0.08 * smoothstep(0.15, 0.75, bgLuma);
    float edgeMask   = hairline * (sideHint + spec * (0.48 + rimBgBoost)) + spec * bevelGlow * 0.14;

    float rimHeadroom = mix(1.0, 0.62, smoothstep(0.68, 0.98, bgLuma));
    vec3  spillRim    = mix(rimCol, clamp(bgWide * 1.40 + 0.22, 0.0, 1.0), 0.28);

    float ptrGlow = 0.0;
    if (liquidPointer.z > 0.5) {
        float pd = length(gl_FragCoord.xy - liquidPointer.xy);
        ptrGlow  = exp(-(pd * pd) / (115.0 * 115.0)) * (hairline * 0.24 + (1.0 - smoothstep(0.8, 4.0, t)) * 0.05);
    }

    float rimAmt = clamp((edgeMask + ptrGlow) * rim * rimHeadroom * mix(0.88, 1.0, liquidDark), 0.0, 0.85);
    col          = mix(col, spillRim, rimAmt * 0.45) + spillRim * (rimAmt * 0.55) * (1.0 - col * 0.35);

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
