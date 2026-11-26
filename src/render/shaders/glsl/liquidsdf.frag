#version 300 es
precision highp float;

uniform sampler2D seedTex;
uniform float     texelScale;
uniform float     maxDistance;

layout(location = 0) out vec4 fragColor;

void main() {
    ivec2 p    = ivec2(gl_FragCoord.xy);
    vec4  seed = texelFetch(seedTex, p, 0);
    float d    = maxDistance;

    if (seed.z >= 0.0) {
        if (seed.xy == vec2(p))
            d = 0.0;
        else
            d = clamp((length(seed.xy - vec2(p)) - 0.5 + seed.z - (1.0 - seed.w)) * texelScale, 0.0, maxDistance);
    }

    fragColor = vec4(d, d, 0.0, 1.0);
}
