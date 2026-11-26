#version 300 es
precision highp float;

uniform sampler2D tex;
uniform vec2      uvPerTexel;
uniform float     maskPadding;
uniform float     alphaThreshold;
uniform float     coverageAlpha;
uniform vec4      liquidKey;

layout(location = 0) out vec4 fragColor;

void main() {
    vec2  texel  = floor(gl_FragCoord.xy);
    vec2  uv     = (texel + 0.5 - maskPadding) * uvPerTexel;
    vec4  px     = (uv.x >= 0.0 && uv.y >= 0.0 && uv.x <= 1.0 && uv.y <= 1.0) ? texture(tex, uv) : vec4(0.0);
    float a      = px.a;
    bool  inside = false;
    float cover  = 0.0;

    if (liquidKey.a > 0.0) {
        if (a >= 3.0 / 255.0) {
            vec3  kCol = liquidKey.rgb / liquidKey.a;
            float cMin = min(px.r, min(px.g, px.b));
            float cMax = max(px.r, max(px.g, px.b));
            bool  matched = false;
            if ((cMax - cMin) <= 3.0 / 255.0) {
                float avg  = (px.r + px.g + px.b) / 3.0;
                float kAvg = (kCol.r + kCol.g + kCol.b) / 3.0;
                float estFg, keyA;
                if (avg >= a * kAvg - 1.5 / 255.0) {
                    estFg = clamp((avg - a * kAvg) / max(1.0 - kAvg, 1e-4), 0.0, a);
                    keyA  = a - estFg;
                } else {
                    keyA  = clamp(avg / max(kAvg, 1e-4), 0.0, a);
                    estFg = a - keyA;
                }
                if (keyA >= 2.5 / 255.0 && keyA <= liquidKey.a * (1.0 - estFg) + 0.004) {
                    cover   = clamp(keyA / max(liquidKey.a * (1.0 - estFg), 1e-4), 0.0, 1.0);
                    inside  = cover > 0.08;
                    matched = true;
                }
            }
            if (!matched && a >= liquidKey.a - 0.004) {
                float fgA = clamp((a - liquidKey.a) / max(1.0 - liquidKey.a, 1e-4), 0.0, 1.0);
                vec3  lo  = (1.0 - fgA) * liquidKey.rgb - vec3(2.5 / 255.0);
                vec3  hi  = vec3(fgA) + (1.0 - fgA) * liquidKey.rgb + vec3(2.5 / 255.0);
                if (all(greaterThanEqual(px.rgb, lo)) && all(lessThanEqual(px.rgb, hi))) {
                    inside = true;
                    cover  = 1.0;
                }
            }
        }
    } else {
        inside = a > alphaThreshold;
        cover  = clamp(a / max(coverageAlpha, 1e-4), 0.0, 1.0);
    }

    fragColor = inside ? vec4(0.0, 0.0, -1.0, cover) : vec4(texel, cover, cover);
}
