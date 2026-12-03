#version 450
/* Same as fs_sample.frag but reads the texel by integer coordinate: no filtering, no derivatives,
 * no LOD selection. If texture() returns zeros while this returns the pattern, the sampler state or
 * the LOD path is at fault; if both return zeros, the sampled read of the imported image is. */
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(binding = 0) uniform sampler2D u_tex;

void main()
{
    o_color = texelFetch(u_tex, ivec2(gl_FragCoord.xy), 0);
}
