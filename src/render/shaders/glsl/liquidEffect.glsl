#ifndef BLUR_SHAPE_UNIFORMS_DECLARED
#define BLUR_SHAPE_UNIFORMS_DECLARED
uniform int       blurShapeCount;
uniform vec4      blurShapeExtents[24];
uniform vec2      blurShapeParams[24];

float blurShapeSdf(vec4 ext, float rad, vec2 pos) {
    vec2  halfSz = 0.5 * ext.zw;
    vec2  center = ext.xy + halfSz;
    float r      = clamp(rad, 0.0, min(halfSz.x, halfSz.y));
    vec2  p      = pos - center;
    vec2  b      = max(halfSz - vec2(r), vec2(0.0));
    vec2  q      = abs(p) - b;
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}
#endif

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
// Per-shape material (lerp-blur-v1 set_material); a negative component inherits the surface value.
uniform vec4      liquidShapeTint[24]; // rgb tint colour, a = tint amount
uniform vec4      liquidShapeLook[24]; // saturation, rim, grain, bezel
uniform vec4      liquidShapeLens[24]; // thickness, dispersion, profile, unused
uniform float     liquidProfile;       // 0 inherit, 1 convex, 2 squircle

float lqTint;
vec3  lqTintColor;
float lqSaturation;
float lqRim;
float lqGrain;
float lqBezel;
float lqThickness;
float lqDispersion;
float lqProfile;

// Inherited lengths scale with the shape (shapeScale); per-shape overrides are absolute pixels.
void liquidUseMaterial(int idx, float shapeScale) {
    lqTint       = liquidTint;
    lqTintColor  = liquidTintColor;
    lqSaturation = liquidSaturation;
    lqRim        = liquidRim;
    lqGrain      = liquidGrain;
    lqBezel      = liquidBezel * shapeScale;
    lqThickness  = liquidThickness * shapeScale;
    lqDispersion = liquidDispersion;
    lqProfile    = liquidProfile;
    if (idx < 0)
        return;
    vec4 tc = liquidShapeTint[idx];
    vec4 lk = liquidShapeLook[idx];
    vec4 ln = liquidShapeLens[idx];
    if (ln.x >= 0.0)
        lqThickness = ln.x;
    if (ln.y >= 0.0)
        lqDispersion = ln.y;
    if (ln.z >= 0.0)
        lqProfile = ln.z;
    if (tc.r >= 0.0)
        lqTintColor = tc.rgb;
    if (tc.a >= 0.0)
        lqTint = tc.a;
    if (lk.x >= 0.0)
        lqSaturation = lk.x;
    if (lk.y >= 0.0)
        lqRim = lk.y;
    if (lk.z >= 0.0)
        lqGrain = lk.z;
    if (lk.w >= 0.0)
        lqBezel = lk.w;
}

const vec3  liquidRimCol       = vec3(0.98, 0.99, 1.0);
const vec2  liquidDefaultLight = vec2(-0.70710678, -0.70710678);
const float liquidGlassEta     = 1.0 / 1.52;
// Paired with liquidSampleRadius() in Liquid.cpp: max |rd.xy / -rd.z| (~0.735 at slope=4, IOR=1.52) * 1.35 ~= 1.0.
const float liquidOpticalScale = 1.35;

// Squircle lens: rim height h(t) = (1 - (1 - t)^4)^(1/4) (t = 0 at the edge, 1 at the end of the bezel),
// slope scaled 2.5x, refracted by n = 1.5 glass; the deviation tan(theta - asin(sin(theta) / n)) is
// normalised by its edge maximum, cot(asin(1 / 1.5)) = sqrt(5) / 2.
float liquidSquircleLens(float t) {
    float u     = 1.0 - clamp(t, 1e-4, 1.0);
    float u3    = u * u * u;
    float slope = 2.5 * u3 / pow(max(1.0 - u3 * u, 1e-6), 0.75);
    float th    = atan(slope);
    float tr    = asin(sin(th) / 1.5);
    return tan(th - tr) / 1.11803399;
}

float liquidHash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 liquidTintColorApply(vec3 col, float tintAmount) {
    float l = dot(col, vec3(0.2126, 0.7152, 0.0722));
    return mix(mix(vec3(l), col, lqSaturation), lqTintColor, tintAmount);
}

vec4 liquidTinted(vec4 c) {
    vec3 col = liquidTintColorApply(c.rgb / max(c.a, 1e-3), lqTint);
    return vec4(clamp(col, 0.0, 1.0) * c.a, c.a);
}

vec2 liquidRefractedUV(vec2 baseUV, vec2 dp, vec2 dx, vec2 dy, vec2 uvMin, vec2 uvMax) {
    return clamp(baseUV + dp.x * dx + dp.y * dy, uvMin, uvMax);
}

vec3 liquidApplyTint(vec3 refracted, out float luma, out vec3 vivid) {
    luma           = dot(refracted, vec3(0.2126, 0.7152, 0.0722));
    vivid          = mix(vec3(luma), refracted, lqSaturation);
    float contrast = mix(1.0 - luma, luma, liquidDark);
    float tintGate = smoothstep(0.0, 0.05, lqTint);
    float effTint  = clamp(lqTint + 0.06 * contrast * tintGate, 0.0, 0.90);
    return mix(vivid, lqTintColor, effTint) + mix(0.025, 0.0, liquidDark) * tintGate;
}

vec3 liquidApplyGrain(vec3 col) {
    if (lqGrain > 1e-4)
        col += (liquidHash(gl_FragCoord.xy) + liquidHash(gl_FragCoord.xy * 1.7 + 17.0) - 1.0) * lqGrain;
    return col;
}

vec4 liquidEffect(sampler2D bgTex, vec2 baseUV, vec2 dx, vec2 dy) {
    float uvScale = liquidUvScale > 0.0 ? liquidUvScale : 1.0;
    float pxScale = liquidPxScale > 0.0 ? liquidPxScale : 1.0;
    vec2  uvPad   = max(1.5 * (abs(dx) + abs(dy)), vec2(0.001));
    vec2  uvMin   = uvPad;
    vec2  uvMax   = vec2(uvScale) - uvPad;
    vec2  safeUV  = clamp(baseUV, uvMin, uvMax);
    liquidUseMaterial(-1, 1.0);

    float tS         = 0.0;
    float t          = 0.0;
    vec2  g          = vec2(0.0);
    float shapeScale = 1.0;

    if (liquidSdfRect.z > 0.0 && liquidSdfRect.w > 0.0) {
        vec2 sdfUV = (gl_FragCoord.xy - liquidSdfRect.xy) / liquidSdfRect.zw;
        if (sdfUV.x < 0.0 || sdfUV.y < 0.0 || sdfUV.x > 1.0 || sdfUV.y > 1.0)
            return liquidTinted(texture(bgTex, safeUV));

        vec4 dist = textureLod(liquidSdf, sdfUV, 0.0);
        tS        = dist.r;
        t         = dist.g;
        if (t <= 0.0 && tS <= 0.02)
            return liquidTinted(texture(bgTex, safeUV));

        g = length(dist.ba) > 1e-4 ? normalize(dist.ba) : vec2(0.0);
    } else if (blurShapeCount > 0) {
        int   bestIdx = -1;
        float minSd   = 1e9;
        for (int i = 0; i < 24; ++i) {
            if (i >= blurShapeCount)
                break;
            vec4  ext = blurShapeExtents[i];
            float sa  = blurShapeParams[i].y;
            if (ext.z <= 0.0 || ext.w <= 0.0 || sa <= 1e-4)
                continue;
            float sd = blurShapeSdf(ext, blurShapeParams[i].x, gl_FragCoord.xy);
            if (sd < minSd) {
                minSd   = sd;
                bestIdx = i;
            }
        }
        if (bestIdx < 0 || minSd > 1.0)
            return liquidTinted(texture(bgTex, safeUV));

        vec4  ext    = blurShapeExtents[bestIdx];
        vec2  halfSz = 0.5 * ext.zw;
        vec2  center = ext.xy + halfSz;
        float r      = clamp(blurShapeParams[bestIdx].x, 0.0, min(halfSz.x, halfSz.y));
        vec2  p      = gl_FragCoord.xy - center;
        vec2  b      = max(halfSz - vec2(r), vec2(0.0));
        vec2  q      = abs(p) - b;
        t            = max(-minSd, 0.001);

        float minDim = min(ext.z, ext.w);
        float refDim = 180.0 * clamp(pxScale, 0.5, 2.5);
        shapeScale   = clamp(minDim / refDim, 0.45, 1.0);
        liquidUseMaterial(bestIdx, shapeScale);
        float effBz  = max(lqBezel, 1.0);

        vec2 sgn = vec2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
        if (q.x > 0.0 && q.y > 0.0) {
            tS = t;
            g  = sgn * normalize(q);
        } else {
            float k  = clamp(effBz * 0.4, 4.0 * pxScale, 12.0 * pxScale);
            float h  = clamp(0.5 + 0.5 * (q.x - q.y) / k, 0.0, 1.0);
            float sm = mix(q.y, q.x, h) + k * h * (1.0 - h);
            tS       = max(r - sm, 0.001);
            g        = normalize(vec2(h * sgn.x, (1.0 - h) * sgn.y));
        }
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
            return liquidTinted(texture(bgTex, safeUV));

        vec2 sgn = vec2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
        if (q.x > 0.0 && q.y > 0.0) {
            tS = t;
            g  = sgn * normalize(q);
        } else {
            float k  = clamp(lqBezel * 0.4, 4.0 * pxScale, 12.0 * pxScale);
            float h  = clamp(0.5 + 0.5 * (q.x - q.y) / k, 0.0, 1.0);
            float sm = mix(q.y, q.x, h) + k * h * (1.0 - h);
            tS       = max(r - sm, 0.0);
            g        = normalize(vec2(h * sgn.x, (1.0 - h) * sgn.y));
        }
    } else {
        return liquidTinted(texture(bgTex, safeUV));
    }

    float strength = clamp(liquidStrength, 0.0, 1.0);
    float bz       = max(lqBezel, 1.0);
    // Flat interior / frost fast path: skip refraction and rim.
    if (strength <= 1e-4 || (tS >= bz && t > 2.2 * pxScale)) {
        vec4  c = texture(bgTex, safeUV);
        float luma;
        vec3  vivid;
        vec3  col = liquidApplyGrain(liquidApplyTint(c.rgb / max(c.a, 1e-3), luma, vivid));
        return vec4(clamp(col, 0.0, 1.0) * c.a, c.a);
    }

    float u        = clamp(tS / bz, 0.0, 1.0);
    float om       = 1.0 - u;
    float slope    = min((om * sqrt(om)) / sqrt(max(u * (2.0 - u), 1e-4)), 4.0);
    vec3  n        = normalize(vec3(g * slope, 1.0));
    vec2  disp;
    if (lqProfile > 1.5)
        disp = -g * (lqThickness * liquidSquircleLens(u)) * strength;
    else {
        vec3 rd = refract(vec3(0.0, 0.0, -1.0), n, liquidGlassEta);
        disp    = (rd.xy / max(-rd.z, 0.30)) * lqThickness * liquidOpticalScale * strength;
    }

    float disperse = clamp(lqDispersion, 0.0, 0.5) * strength;
    vec4  c;
    if (disperse <= 1e-3 || dot(disp, disp) < 0.25)
        c = texture(bgTex, liquidRefractedUV(baseUV, disp, dx, dy, uvMin, uvMax));
    else {
        vec3 s0       = texture(bgTex, liquidRefractedUV(baseUV, disp * (1.0 - disperse), dx, dy, uvMin, uvMax)).rgb;
        vec3 s1       = texture(bgTex, liquidRefractedUV(baseUV, disp * (1.0 - 0.5 * disperse), dx, dy, uvMin, uvMax)).rgb;
        vec4 s2       = texture(bgTex, liquidRefractedUV(baseUV, disp, dx, dy, uvMin, uvMax));
        vec3 s3       = texture(bgTex, liquidRefractedUV(baseUV, disp * (1.0 + 0.5 * disperse), dx, dy, uvMin, uvMax)).rgb;
        vec3 s4       = texture(bgTex, liquidRefractedUV(baseUV, disp * (1.0 + disperse), dx, dy, uvMin, uvMax)).rgb;
        vec3 spectral = vec3(
            0.50 * (s0.r + s1.r),
            0.25 * s1.g + 0.50 * s2.g + 0.25 * s3.g,
            0.50 * (s3.b + s4.b)
        );
        c             = vec4(spectral, s2.a);
    }

    float luma;
    vec3  vivid;
    vec3  col = liquidApplyTint(c.rgb / max(c.a, 1e-3), luma, vivid);

    float rim     = clamp(lqRim, 0.0, 2.0) * strength;
    float sp      = clamp(liquidSplay, 0.0, 1.0);
    vec2  light   = length(liquidLightDir) > 1e-4 ? normalize(liquidLightDir) : liquidDefaultLight;
    float lDot    = dot(g, light);
    float primary = pow(max(lDot, 0.0), mix(4.2, 1.3, sp));
    float opposed = pow(max(-lDot, 0.0), mix(4.8, 1.6, sp)) * mix(0.55, 0.78, sp);
    float dirSpec = primary + opposed;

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
    vec3  spillRim    = mix(liquidRimCol, clamp(vivid * 1.45 + 0.22, 0.0, 1.0), 0.34);
    float rimAmt      = clamp(rimMask * rim * rimHeadroom, 0.0, 0.90);
    col               = mix(col, spillRim, rimAmt * 0.40) + spillRim * (rimAmt * 0.60) * (1.0 - col * 0.40);

    col = liquidApplyGrain(col);
    return vec4(clamp(col, 0.0, 1.0) * c.a, c.a);
}
