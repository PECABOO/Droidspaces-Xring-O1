#version 450
/* Fullscreen triangle without a vertex buffer: (0,0) (2,0) (0,2) in uv space becomes
 * (-1,-1) (3,-1) (-1,3) in clip space. uv therefore covers [0,1]x[0,1] over the target, and at
 * every pixel centre it lands exactly on the centre of the matching source texel. */
layout(location = 0) out vec2 v_uv;

void main()
{
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
