#version 450
layout(set = 0, binding = 256, std140) uniform U0 { uvec4 val; } u0;
layout(location = 0) out uvec4 o;
void main() {
    o = u0.val;
}
