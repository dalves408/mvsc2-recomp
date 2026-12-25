#version 450
// A rectangle in clip space, from its corner numbers: the picture and the layers over it.
layout(set = 1, binding = 0) uniform U { vec4 dst; vec4 src; };   // x0 y0 x1 y1, clip space; the same of the texture, 0..1
layout(location = 0) out vec2 uv;
void main() {
    vec2 q = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    uv = mix(src.xy, src.zw, q);
    gl_Position = vec4(mix(dst.xy, dst.zw, q), 0.0, 1.0);
}
