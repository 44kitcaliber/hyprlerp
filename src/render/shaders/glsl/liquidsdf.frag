#version 300 es
precision highp float;

uniform sampler2D seedTex;
uniform float     texelScale;
uniform float     maxDistance;

layout(location = 0) out vec4 fragColor;

void main() {
    ivec2 p      = ivec2(gl_FragCoord.xy);
    vec4  seed   = texelFetch(seedTex, p, 0);
    float d      = maxDistance;
    vec2  outDir = vec2(0.0);

    if (seed.w < 0.5) {
        d = 0.0;
        if (seed.w > 0.08 && seed.z >= 0.0) {
            float len = length(seed.xy);
            if (len > 1e-4)
                outDir = -seed.xy / len;
        }
    } else if (seed.z >= 0.0) {
        float len = length(seed.xy);
        d         = clamp(len * texelScale, 0.0, maxDistance);
        if (len > 1e-4)
            outDir = seed.xy / len;
    }

    fragColor = vec4(d, d, outDir.x, outDir.y);
}
