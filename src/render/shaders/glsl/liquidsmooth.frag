#version 300 es
precision highp float;

uniform sampler2D distTex;
uniform ivec2     maskSize;
uniform ivec2     direction;

layout(location = 0) out vec4 fragColor;

void main() {
    const float W[3] = float[3](0.2941176, 0.2352941, 0.1176471);
    ivec2       p    = ivec2(gl_FragCoord.xy);
    ivec2       hi   = maskSize - ivec2(1);

    ivec2       pc   = clamp(p, ivec2(0), hi);
    vec4        c0   = texelFetch(distTex, pc, 0);
    float       accD = c0.r * W[0];
    vec2        accN = c0.ba * W[0];

    for (int i = 1; i < 3; ++i) {
        ivec2 off = direction * i;
        vec4  cp  = texelFetch(distTex, clamp(p + off, ivec2(0), hi), 0);
        vec4  cm  = texelFetch(distTex, clamp(p - off, ivec2(0), hi), 0);
        accD += (cp.r + cm.r) * W[i];
        accN += (cp.ba + cm.ba) * W[i];
    }

    fragColor = vec4(accD, c0.g, accN.x, accN.y);
}
