#version 320 es

uniform mat3 proj;
uniform vec4 color;
uniform vec4 texUVRect;

layout(location = 0) in vec2 pos;
layout(location = 1) in vec2 texcoord;
layout(location = 2) in vec2 texcoordMatte;

out vec4 v_color;
out vec2 v_texcoord;
out vec2 v_texcoordMatte;

void main() {
    gl_Position = vec4(proj * vec3(pos, 1.0), 1.0);
    v_color = color;
    v_texcoord = texUVRect.xy + texcoord * (vec2(1.0) + texUVRect.zw);
    v_texcoordMatte = texcoordMatte;
}
