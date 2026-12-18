// Shadow lookup of a dynamic light (r_dlightShadows, tr_dlightshadow.c).
// Prepended to the light passes that define USE_DSHADOW.
#ifdef GL_ES
precision highp sampler2DShadow;
#endif
uniform sampler2DShadow u_DShadowMap;
uniform vec4 u_DShadowInfo0; // x: the light's row in the atlas, y: drawn faces (bits), z, w: depth = z - w / distance
uniform vec4 u_DShadowInfo1; // x: texel size per unit of distance, y: the face's share of its tile, zw: 1 / atlas size
uniform vec4 u_DShadowInfo2; // x: normal bias, y: slope bias, z: depth bias (texels), w: PCF quality

float DShadowTap(vec2 tc, vec2 offset, float depth)
{
	return texture(u_DShadowMap, vec3((tc + offset) * u_DShadowInfo1.zw, depth));
}

// toFrag: from the light to the surface; n: the geometric normal, facing
// the light where lit; NL: their cosine.  1 lit, 0 in shadow.
float DlightShadow(vec3 toFrag, vec3 n, float NL)
{
	if (u_DShadowInfo0.y < 0.5)
		return 1.0;

	vec3 a = abs(toFrag);
	float texel = max(a.x, max(a.y, a.z)) * u_DShadowInfo1.x;
	NL = clamp(NL, 0.05, 1.0);
	float tanT = min(sqrt(1.0 - NL * NL) / NL, 8.0);

	// normal offset, then the face and its coordinates (tr_dlightshadow.c's table)
	vec3 p = toFrag + n * (u_DShadowInfo2.x * texel);
	a = abs(p);
	float face, z;
	vec2 st;
	if (a.x >= a.y && a.x >= a.z)
	{
		z = a.x;
		face = p.x > 0.0 ? 0.0 : 1.0;
		st = vec2(p.x > 0.0 ? -p.y : p.y, p.z);
	}
	else if (a.y >= a.z)
	{
		z = a.y;
		face = p.y > 0.0 ? 2.0 : 3.0;
		st = vec2(p.y > 0.0 ? p.x : -p.x, p.z);
	}
	else
	{
		z = a.z;
		face = p.z > 0.0 ? 4.0 : 5.0;
		st = vec2(-p.y, p.z > 0.0 ? -p.x : p.x);
	}

	// a face that was not drawn lights nothing on screen: lit
	if (mod(floor(u_DShadowInfo0.y / exp2(face) + 0.001), 2.0) < 0.5)
		return 1.0;

	// texel coordinates in the atlas: a tile is 1 / (6 x 8) of it
	vec2 tile = vec2(1.0 / (6.0 * u_DShadowInfo1.z), 1.0 / (8.0 * u_DShadowInfo1.w));
	vec2 tc = (vec2(face, u_DShadowInfo0.x) + 0.5 + 0.5 * u_DShadowInfo1.y * st / z) * tile;

	float zc = max(z - texel * (u_DShadowInfo2.z + u_DShadowInfo2.y * tanT), 0.01);
	float depth = u_DShadowInfo0.z - u_DShadowInfo0.w / zc;

	if (u_DShadowInfo2.w < 0.5)
		return DShadowTap(tc, vec2(0.0), depth);

	if (u_DShadowInfo2.w < 1.5)
	{
		// four bilinear taps: a 3 x 3 texel tent
		return 0.25 * (DShadowTap(tc, vec2(-0.5, -0.5), depth) + DShadowTap(tc, vec2(0.5, -0.5), depth) +
		               DShadowTap(tc, vec2(-0.5, 0.5), depth) + DShadowTap(tc, vec2(0.5, 0.5), depth));
	}

	// nine bilinear taps a texel apart: a 4 x 4 texel tent (the guard band is 3)
	float s = 0.0;
	for (int j = -1; j <= 1; j++)
		for (int i = -1; i <= 1; i++)
			s += DShadowTap(tc, vec2(float(i), float(j)), depth);
	return s / 9.0;
}
