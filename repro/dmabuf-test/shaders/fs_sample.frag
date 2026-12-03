#version 450
/* Samples the imported dma-buf exactly like a compositor samples a client buffer: a combined image
 * sampler bound at set 0 binding 0, NEAREST so the texel-for-texel comparison is unambiguous. */
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(binding = 0) uniform sampler2D u_tex;

void main()
{
    o_color = texture(u_tex, v_uv);
}
