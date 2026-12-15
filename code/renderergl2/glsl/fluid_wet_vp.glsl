// Liquid gore (tr_fluid.c): wet films over the blood stains.  A quad in the
// stain's plane, a little larger and lifted off it; the fragment shader
// finds the real surface under each pixel from the depth.

uniform sampler2D u_Data;   // 5 texels per film (a row a slot), see R_FluidAddEntity
uniform sampler2D u_Order;  // the slots of the live films, grouped by shape
uniform int u_First;        // where this shape's films start in u_Order

// the film's data, read here once instead of in every fragment
flat out vec4 var_Center;   // centre, dryness
flat out vec4 var_U;        // u half extent, uv offset u
flat out vec4 var_V;        // v half extent, uv offset v
flat out vec4 var_Normal;   // normal, wetness
flat out vec4 var_Tex;      // uv scale, thickness, run drain
flat out vec2 var_Len2;     // squared lengths of u and v

void main()
{
	int id = int(texelFetch(u_Order, ivec2(u_First + gl_VertexID / 6, 0), 0).r);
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

	var_Center = d0;
	var_U = d1;
	var_V = d2;
	var_Normal = d3;
	var_Tex = d4;
	var_Len2 = vec2(dot(d1.xyz, d1.xyz), dot(d2.xyz, d2.xyz));

	vec3 world = d0.xyz + c.x * d1.xyz * 1.04 + c.y * d2.xyz * 1.04 + d3.xyz * 2.5;
	gl_Position = u_MVP * vec4(world, 1.0);

	// a stain less than about 1.5 pixels across adds nothing that shows:
	// its quad goes off screen, no fragment runs
	float r = sqrt(var_Len2.x + var_Len2.y);
	float w = dot(d0.xyz - u_ViewOrigin, u_ViewForward);
	if (w > r + 4.0 && 2.0 * r * u_Rect.w * 0.5 / (w * u_Tan.y) < 1.5)
		gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
}
