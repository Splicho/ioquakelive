// Liquid gore (tr_fluid.c): wet films over the blood stains.  A quad in the
// stain's plane, a little larger and lifted off it; the fragment shader
// finds the real surface under each pixel from the depth.

uniform sampler2D u_Data;   // 5 texels per film, see R_FluidAddEntity
uniform int u_First;

flat out int var_Id;

void main()
{
	int id = u_First + gl_VertexID / 6;
	int corner = gl_VertexID - (gl_VertexID / 6) * 6;

	vec4 d0 = texelFetch(u_Data, ivec2(0, id), 0);
	vec4 d1 = texelFetch(u_Data, ivec2(1, id), 0);
	vec4 d2 = texelFetch(u_Data, ivec2(2, id), 0);
	vec4 d3 = texelFetch(u_Data, ivec2(3, id), 0);
	vec4 d4 = texelFetch(u_Data, ivec2(4, id), 0);

	vec2 c;
	if (corner == 0)      c = vec2(-1.0, -1.0);
	else if (corner == 1) c = vec2( 1.0, -1.0);
	else if (corner == 2) c = vec2( 1.0,  1.0);
	else if (corner == 3) c = vec2(-1.0, -1.0);
	else if (corner == 4) c = vec2( 1.0,  1.0);
	else                  c = vec2(-1.0,  1.0);

	vec3 world = d0.xyz + c.x * d1.xyz * 1.04 + c.y * d2.xyz * 1.04 + d3.xyz * 2.5;
	var_Id = id;
	gl_Position = u_MVP * vec4(world, 1.0);
}
