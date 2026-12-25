#version 450
layout(set = 2, binding = 0) uniform sampler2D t0;
layout(set = 3, binding = 0) uniform U { vec2 tdim; uint textured, afunc; float aref; uint flags; };
layout(location = 0) in vec4 ic;
layout(location = 1) in vec2 iuv;
layout(location = 0) out vec4 o;
void main() {
    vec4 c = ic;
    if (textured != 0u) {
        vec4 t = texture(t0, iuv / tdim);
        if ((flags & 5u) != 0u) t.a = 1.0;
        if ((flags & 2u) != 0u) t.rgb = vec3(1.0);
        c *= t;
    }
    float a = c.a * 255.0, r = aref;
    bool ok = true;
    if (afunc == 0x200u) ok = false; else if (afunc == 0x201u) ok = a < r - 0.5;
    else if (afunc == 0x202u) ok = abs(a - r) < 0.5; else if (afunc == 0x203u) ok = a < r + 0.5;
    else if (afunc == 0x204u) ok = a > r + 0.5; else if (afunc == 0x205u) ok = abs(a - r) >= 0.5;
    else if (afunc == 0x206u) ok = a > r - 0.5;
    if (!ok) discard;
    o = c;
}
