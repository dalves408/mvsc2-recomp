#version 450
// A triangle of the game, in surface pixels (src/gpu_backend.c's vs).
layout(location = 0) in vec4 p;
layout(location = 1) in vec4 c;      // B, G, R, A in memory
layout(location = 2) in vec2 uv;
layout(set = 1, binding = 0) uniform U { vec2 surf; vec2 pad; };
layout(location = 0) out vec4 oc;
layout(location = 1) out vec2 ouv;
void main() {
    float w = 1.0 / max(p.w, 1e-20);
    float nx = p.x / surf.x * 2.0 - 1.0, ny = 1.0 - p.y / surf.y * 2.0, nz = clamp(p.z / 16777215.0, 0.0, 1.0);
    gl_Position = vec4(nx * w, ny * w, nz * w, w);
    oc = c.bgra;
    ouv = uv;
}
