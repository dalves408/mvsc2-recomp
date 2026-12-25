#version 450
// mode 0: as it is. 1: whole source pixels with soft edges (sharp picture at any size). 2: the average of the source pixels
// under each output pixel (a smaller window).
layout(set = 2, binding = 0) uniform sampler2D t;
layout(set = 3, binding = 0) uniform U { vec2 size; vec2 ratio; uint mode; float alpha; uint opaque; uint pad; };
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
void main() {
    vec4 c;
    if (mode == 1u) {
        vec2 px = uv * size, r = max(1.0 / ratio, vec2(1.0));      // output pixels per source pixel
        vec2 e = fract(px - 0.5);
        c = texture(t, (floor(px - 0.5) + 0.5 + clamp((e - 0.5) * r + 0.5, 0.0, 1.0)) / size);
    } else if (mode == 2u) {
        vec2 r = max(ratio, vec2(1.0));
        ivec2 n = ivec2(min(ceil(r), vec2(8.0)));
        c = vec4(0.0);
        for (int y = 0; y < n.y; y++) for (int x = 0; x < n.x; x++)
            c += texture(t, uv + ((vec2(x, y) + 0.5) / vec2(n) - 0.5) * r / size);
        c /= float(n.x * n.y);
    } else c = texture(t, uv);
    if (opaque != 0u) c.a = 1.0;
    o = c * alpha;
}
