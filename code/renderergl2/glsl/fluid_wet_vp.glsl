// Liquid gore (tr_fluid.c): wet films over the blood stains.  A quad in the
// stain's plane, a little larger and lifted off it; the fragment shader
// finds the real surface under each pixel from the depth.
//
// WETNESS_MASK (FX-42, r_wetness): the same films into the wetness mask,
// a little larger again for the damp halo around the blood; films that
// leave the surface dry (the sixth texel 0) go off screen.
// WATER_PATCH (FX-42): the wet patches of water splashes instead, a disc
// each from u_Patches (origin + radius, normal + wetness and seed).

#if defined(WATER_PATCH)
uniform vec4 u_Patches[128];
#else
uniform sampler2D u_Data;   // 6 texels per film (a row a slot), see R_FluidAddEntity
uniform sampler2D u_Order;  // the slots of the live films, grouped by shape
uniform int u_First;        // where this shape's films start in u_Order
#endif

// the film's data, read here once instead of in every fragment
flat out vec4 var_Center;   // centre, dryness
flat out vec4 var_U;        // u half extent, uv offset u
flat out vec4 var_V;        // v half extent, uv offset v
flat out vec4 var_Normal;   // normal, wetness
flat out vec4 var_Tex;      // uv scale, thickness, run drain
flat out vec2 var_Len2;     // squared lengths of u and v
#if defined(WETNESS_MASK)
flat out float var_Surf;    // how wet it leaves the surface
#endif

void main()
{
	int corner = gl_VertexID - (gl_VertexID / 6) * 6;
	vec2 c;
	if (corner == 0)      c = vec2(-1.0, -1.0);
	else if (corner == 1) c = vec2( 1.0, -1.0);
	else if (corner == 2) c = vec2( 1.0,  1.0);
	else if (corner == 3) c = vec2(-1.0, -1.0);
	else if (corner == 4) c = vec2( 1.0,  1.0);
	else                  c = vec2(-1.0,  1.0);

#if defined(WATER_PATCH)
	int id = gl_VertexID / 6;
	vec4 p0 = u_Patches[id * 2];
	vec4 p1 = u_Patches[id * 2 + 1];
	vec3 n = normalize(p1.xyz);
	vec3 t = normalize(cross(n, abs(n.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0)));
	vec3 b = cross(n, t);

	var_Center = vec4(p0.xyz, p0.w);
	var_U = vec4(t * p0.w, 0.0);
	var_V = vec4(b * p0.w, 0.0);
	var_Normal = vec4(n, fract(p1.w));
	var_Tex = vec4(floor(p1.w), 0.0, 0.0, 0.0);
	var_Len2 = vec2(p0.w * p0.w);

	vec3 world = p0.xyz + (c.x * t + c.y * b) * p0.w * 1.05 + n * 2.5;
	gl_Position = u_MVP * vec4(world, 1.0);
	float r = p0.w * 1.42;
	vec3 centre = p0.xyz;
#else
	int id = int(texelFetch(u_Order, ivec2(u_First + gl_VertexID / 6, 0), 0).r);

	vec4 d0 = texelFetch(u_Data, ivec2(0, id), 0);
	vec4 d1 = texelFetch(u_Data, ivec2(1, id), 0);
	vec4 d2 = texelFetch(u_Data, ivec2(2, id), 0);
	vec4 d3 = texelFetch(u_Data, ivec2(3, id), 0);
	vec4 d4 = texelFetch(u_Data, ivec2(4, id), 0);

	var_Center = d0;
	var_U = d1;
	var_V = d2;
	var_Normal = d3;
	var_Tex = d4;
	var_Len2 = vec2(dot(d1.xyz, d1.xyz), dot(d2.xyz, d2.xyz));

  #if defined(WETNESS_MASK)
	// the damp halo reaches a little past the blood
	float grow = 1.2;
	var_Surf = texelFetch(u_Data, ivec2(5, id), 0).x;
  #else
	float grow = 1.04;
  #endif
	vec3 world = d0.xyz + c.x * d1.xyz * grow + c.y * d2.xyz * grow + d3.xyz * 2.5;
	gl_Position = u_MVP * vec4(world, 1.0);
	float r = sqrt(var_Len2.x + var_Len2.y);
  #if defined(WETNESS_MASK)
	r *= grow;
  #endif
	vec3 centre = d0.xyz;
  #if defined(WETNESS_MASK)
	if (var_Surf <= 0.0)
		gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
  #endif
#endif

	// a stain less than about 1.5 pixels across adds nothing that shows:
	// its quad goes off screen, no fragment runs
	float w = dot(centre - u_ViewOrigin, u_ViewForward);
	if (w > r + 4.0 && 2.0 * r * u_Rect.w * 0.5 / (w * u_Tan.y) < 1.5)
		gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
}
