#version 300 es
precision highp float;

uniform sampler2D distTex;
uniform ivec2     maskSize;
uniform ivec2     direction;

layout(location = 0) out vec4 fragColor;

void main() {
    const float W[5] = float[5](0.2270270, 0.1945946, 0.1216216, 0.0540540, 0.0162162);
    ivec2       p    = ivec2(gl_FragCoord.xy);
    ivec2       hi   = maskSize - ivec2(1);

    ivec2       pc    = clamp(p, ivec2(0), hi);
    float       acc   = texelFetch(distTex, pc, 0).r * W[0];
    float       sharp = texelFetch(distTex, pc, 0).g;

    for (int i = 1; i < 5; ++i) {
        ivec2 off = direction * i;
        acc += texelFetch(distTex, clamp(p + off, ivec2(0), hi), 0).r * W[i];
        acc += texelFetch(distTex, clamp(p - off, ivec2(0), hi), 0).r * W[i];
    }

    fragColor = vec4(acc, sharp, 0.0, 1.0);
}
