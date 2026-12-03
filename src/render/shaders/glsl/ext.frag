#version 300 es

#define ALLOW_INCLUDES
#extension GL_ARB_shading_language_include : enable
#extension GL_OES_EGL_image_external_essl3 : require

precision                  highp float;
in vec2                    v_texcoord;
uniform samplerExternalOES tex;
uniform float              alpha;

uniform float              radius;
uniform float              roundingPower;
uniform vec2               topLeft;
uniform vec2               fullSize;
#include "rounding.glsl"

uniform int  discardOpaque;
uniform int  discardAlpha;
uniform int  discardAlphaValue;

uniform int  applyTint;
uniform vec3 tint;

layout(location = 0) out vec4 fragColor;
void main() {
    vec4 pixColor;
    if (radius > 0.0) {
        vec2 dx        = dFdx(v_texcoord);
        vec2 dy        = dFdy(v_texcoord);
        vec2 texSize   = vec2(textureSize(tex, 0));
        vec2 footprint = (abs(dx) + abs(dy)) * texSize;
        vec2 edgeDist  = min(gl_FragCoord.xy - topLeft, topLeft + fullSize - gl_FragCoord.xy);
        if (max(footprint.x, footprint.y) > 1.25 && min(edgeDist.x, edgeDist.y) > 1.0) {
            vec2 o1  = dx * 0.35 + dy * 0.12;
            vec2 o2  = -dx * 0.12 + dy * 0.35;
            pixColor = (texture(tex, v_texcoord + o1) + texture(tex, v_texcoord - o1) + texture(tex, v_texcoord + o2) + texture(tex, v_texcoord - o2)) * 0.25;
        } else {
            pixColor = texture(tex, v_texcoord);
        }
    } else {
        pixColor = texture(tex, v_texcoord);
    }

    if (discardOpaque == 1 && pixColor[3] * alpha == 1.0)
        discard;

    if (applyTint == 1) {
        pixColor[0] = pixColor[0] * tint[0];
        pixColor[1] = pixColor[1] * tint[1];
        pixColor[2] = pixColor[2] * tint[2];
    }

    if (radius > 0.0)
        pixColor = rounding(pixColor, radius, roundingPower, topLeft, fullSize);

    fragColor = pixColor * alpha;
}
