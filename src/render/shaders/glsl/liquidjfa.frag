#version 300 es
precision highp float;

uniform sampler2D seedTex;
uniform ivec2     maskSize;
uniform int       jumpStep;

layout(location = 0) out vec4 fragColor;

void main() {
    ivec2 p        = ivec2(gl_FragCoord.xy);
    vec3  best     = vec3(0.0, 0.0, -1.0);
    float bestDist = 1e20;
    float selfW    = 0.0;

    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            ivec2 q = p + ivec2(x, y) * jumpStep;
            if (q.x < 0 || q.y < 0 || q.x >= maskSize.x || q.y >= maskSize.y)
                continue;

            vec4 s = texelFetch(seedTex, q, 0);
            if (x == 0 && y == 0)
                selfW = s.w;
            if (s.z < 0.0)
                continue;

            vec2  diff   = s.xy + vec2(q - p);
            float distSq = dot(diff, diff);
            if (distSq < bestDist) {
                bestDist = distSq;
                best     = vec3(diff, s.z);
            }
        }
    }

    fragColor = vec4(best, selfW);
}
