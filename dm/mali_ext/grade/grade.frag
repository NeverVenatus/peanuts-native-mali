#version 450
// PEANUTS: the present's colour grade (vka_present.c grade_copy, DM_VK_GRADE): the window texture drawn into the letterbox of the swapchain image with a brightness gain, a
// contrast and a saturation, nothing else (one bilinear sample per pixel; neutral 1,1,1 is never drawn: the present's own blit or copy stays). Drawn with fsr.vert's covering
// triangle. The swapchain pixel q is turned back to the letterbox pixel by q.x * m.xy + q.y * m.zw + t (crt.frag's turns, for a pre-rotated swapchain).
layout(set = 0, binding = 0) uniform sampler2D tex;
layout(push_constant) uniform P {
    ivec4 m; ivec2 t;
    vec2 size;   // the letterbox in pixels (dw, dh)
    vec4 uv;     // texture coordinates = uv.xy + l * uv.zw for the letterbox's own l in 0..1 (uv.w < 0: the texture is stored bottom-up)
    vec4 G;      // brightness gain, contrast around 0.5, saturation (0 = grey, 1 = as is), unused
} pc;
layout(location = 0) out vec4 o;

void main() {
    ivec2 q = ivec2(gl_FragCoord.xy);
    vec2 p = vec2(q.x * pc.m.xy + q.y * pc.m.zw + pc.t) + 0.5;
    vec2 l = p / pc.size;
    vec3 c = texture(tex, pc.uv.xy + l * pc.uv.zw).rgb * pc.G.x;
    c = (c - 0.5) * pc.G.y + 0.5;
    c = mix(vec3(dot(c, vec3(0.2126, 0.7152, 0.0722))), c, pc.G.z);
    o = vec4(clamp(c, 0.0, 1.0), 1.0);
}
