#version 300 es
precision highp float;

uniform sampler2D tex;
uniform vec2      uvOrigin;
uniform vec2      uvPerTexel;
uniform float     maskPadding;
uniform float     alphaThreshold;
uniform float     coverageAlpha;
uniform vec4      liquidKey;

layout(location = 0) out vec4 fragColor;

bool matchesOverKey(vec4 px, vec4 key) {
    float fgA = clamp((px.a - key.a) / max(1.0 - key.a, 1e-4), 0.0, 1.0);
    vec3  lo  = (1.0 - fgA) * key.rgb - vec3(2.5 / 255.0);
    vec3  hi  = vec3(fgA) + (1.0 - fgA) * key.rgb + vec3(2.5 / 255.0);
    return all(greaterThanEqual(px.rgb, lo)) && all(lessThanEqual(px.rgb, hi));
}

float sampleCover(vec2 texelPos) {
    vec2 uv = uvOrigin + (texelPos + 0.5 - maskPadding) * uvPerTexel;
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)
        return 0.0;

    vec4  px = texture(tex, uv);
    float a  = px.a;

    if (liquidKey.a > 0.0) {
        if (a < 3.0 / 255.0)
            return 0.0;

        vec3  kCol   = liquidKey.rgb / liquidKey.a;
        float cMin   = min(px.r, min(px.g, px.b));
        float cMax   = max(px.r, max(px.g, px.b));
        float avg    = (px.r + px.g + px.b) / 3.0;
        float kAvg   = (kCol.r + kCol.g + kCol.b) / 3.0;
        bool  isGray = (cMax - cMin) <= 3.0 / 255.0;

        // Pure shape_color (anti-aliased outer edges and fading empty glass).
        if (isGray && abs(avg - a * kAvg) <= 1.0 / 255.0)
            return clamp(a / max(liquidKey.a, 1e-4), 0.0, 1.0);

        // Gray fg (anti-aliased rim or icon) over shape_color: solve SRC_OVER before interior fallbacks.
        if (isGray) {
            float estFg, keyA;
            if (avg >= a * kAvg - 1.5 / 255.0) {
                estFg = clamp((avg - a * kAvg) / max(1.0 - kAvg, 1e-4), 0.0, a);
                keyA  = a - estFg;
            } else {
                keyA  = clamp(avg / max(kAvg, 1e-4), 0.0, a);
                estFg = a - keyA;
            }
            if (keyA >= 2.5 / 255.0 && keyA <= liquidKey.a * (1.0 - estFg) + 0.004)
                return clamp(keyA / max(liquidKey.a * (1.0 - estFg), 1e-4), 0.0, 1.0);
        }

        // Foreground composited over full shape_color (colored, mid-gray, or opaque fg).
        if (a >= liquidKey.a - 0.004 && matchesOverKey(px, liquidKey))
            return 1.0;

        // Foreground composited over fading shape_color (panel opacity >= 0.45).
        vec4 fadedKey = 0.45 * liquidKey;
        if (a >= fadedKey.a && matchesOverKey(px, fadedKey))
            return clamp(a / max(liquidKey.a, 1e-4), 0.55, 1.0);

        return 0.0;
    }

    if (a <= alphaThreshold)
        return 0.0;
    return clamp((a - alphaThreshold) / max(coverageAlpha - alphaThreshold, 1e-4), 0.0, 1.0);
}

// Sub-pixel distance from pixel centre to the 0.5 contour along unit inward normal g.
float edgeDF(vec2 g, float a) {
    vec2  ag = abs(g);
    float gx = max(ag.x, ag.y);
    float gy = min(ag.x, ag.y);
    if (gx < 1e-4)
        return 0.5 - a;
    float a1 = 0.5 * gy / gx;
    if (a < a1)
        return 0.5 * (gx + gy) - sqrt(max(2.0 * gx * gy * a, 0.0));
    if (a < 1.0 - a1)
        return (0.5 - a) * gx;
    return -0.5 * (gx + gy) + sqrt(max(2.0 * gx * gy * (1.0 - a), 0.0));
}

void main() {
    vec2  p = floor(gl_FragCoord.xy);
    float c = sampleCover(p);

    if (c >= 0.98) {
        fragColor = vec4(0.0, 0.0, -1.0, 1.0);
        return;
    }

    float cT   = sampleCover(p + vec2( 0.0, -1.0));
    float cL   = sampleCover(p + vec2(-1.0,  0.0));
    float cR   = sampleCover(p + vec2( 1.0,  0.0));
    float cB   = sampleCover(p + vec2( 0.0,  1.0));
    float min4 = min(min(cT, cB), min(cL, cR));
    float max4 = max(max(cT, cB), max(cL, cR));

    if (c >= 0.5 && min4 >= 0.5) {
        fragColor = vec4(0.0, 0.0, -1.0, 1.0);
        return;
    }
    if (c < 0.5 && max4 < 0.5) {
        fragColor = vec4(0.0, 0.0, -1.0, 0.0);
        return;
    }

    float cTL = sampleCover(p + vec2(-1.0, -1.0));
    float cTR = sampleCover(p + vec2( 1.0, -1.0));
    float cBL = sampleCover(p + vec2(-1.0,  1.0));
    float cBR = sampleCover(p + vec2( 1.0,  1.0));

    vec2 gIn = vec2(
        (cTR + 2.0 * cR + cBR) - (cTL + 2.0 * cL + cBL),
        (cBL + 2.0 * cB + cBR) - (cTL + 2.0 * cT + cTR)
    );
    if (length(gIn) > 1e-4) {
        vec2  nIn = normalize(gIn);
        float df  = clamp(edgeDF(nIn, c), -0.75, 0.75);
        fragColor = vec4(nIn * df, 1.0, c);
    } else {
        fragColor = c < 0.5 ? vec4(0.0, 0.0, 1.0, c) : vec4(0.0, 0.0, -1.0, c);
    }
}
