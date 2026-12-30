#version 450
// A pixel of the game. Made in 12 kinds (build.sh), each with only the steps its draws need: on a phone this was most of a frame's time.
// TEX: 0 none, 1 a texture, 2 a texture of which not all channels count. TEST, the alpha test: 0 none (no discard, which would keep the
// chip from its shortcuts), 1 greater, 2 greater or equal, 3 any other. The corners' uv come in parts of the texture (render_gpu.c).
layout(set = 2, binding = 0) uniform sampler2D t0;
layout(set = 3, binding = 0) uniform U { float aref; uint afunc, flags, pad; };
layout(location = 0) in vec4 ic;
layout(location = 1) in vec2 uv;
layout(location = 0) out vec4 o;
void main() {
    vec4 c = ic;
#if TEX
    vec4 t = texture(t0, uv);
#if TEX == 2
    if ((flags & 5u) != 0u) t.a = 1.0;
    if ((flags & 2u) != 0u) t.rgb = vec3(1.0);
#endif
    c *= t;
#endif
#if TEST == 1
    if (!(c.a * 255.0 > aref + 0.5)) discard;
#elif TEST == 2
    if (!(c.a * 255.0 > aref - 0.5)) discard;
#elif TEST == 3
    float a = c.a * 255.0, r = aref;
    bool ok = true;
    if (afunc == 0x200u) ok = false; else if (afunc == 0x201u) ok = a < r - 0.5;
    else if (afunc == 0x202u) ok = abs(a - r) < 0.5; else if (afunc == 0x203u) ok = a < r + 0.5;
    else if (afunc == 0x204u) ok = a > r + 0.5; else if (afunc == 0x205u) ok = abs(a - r) >= 0.5;
    else if (afunc == 0x206u) ok = a > r - 0.5;
    if (!ok) discard;
#endif
    o = c;
}
