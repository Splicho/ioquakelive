// Liquid gore drops and lumps (tr_fluid.c), splatted into the depth target
// (DEPTH_PASS: the nearest surface, view depth) or summed into the
// thickness target (THICK_PASS: chord length, darkness, coverage).
//
// Each drop is a sphere stretched along its velocity (volume kept), then
// flattened along where it hit, with a radius that changes with direction
// (noise, animated for lumps), so no two look alike and none is a ball.

uniform sampler2D u_Data;

in vec3 var_World;
flat in int var_Id;

out vec4 out_Color;

// inverse of a scale by sPar along unit a and sPerp across it
vec3 InvScale(vec3 v, vec3 a, float sPar, float sPerp)
{
	return v / sPerp + (1.0 / sPar - 1.0 / sPerp) * dot(v, a) * a;
}

void main()
{
	vec4 d0 = texelFetch(u_Data, ivec2(0, var_Id), 0);   // centre, radius
	vec4 d1 = texelFetch(u_Data, ivec2(1, var_Id), 0);   // stretch axis, length factor
	vec4 d2 = texelFetch(u_Data, ivec2(2, var_Id), 0);   // squash axis, scale along it
	vec4 d3 = texelFetch(u_Data, ivec2(3, var_Id), 0);   // seed, darkness, wobble (+1 lump), age

	vec3 rd = normalize(var_World - u_ViewOrigin);
	vec3 o = u_ViewOrigin - d0.xyz;

	float e = max(d1.w, 1.0);
	float k = clamp(d2.w, 0.1, 1.0);
	vec3 ou = InvScale(InvScale(o, d2.xyz, k, inversesqrt(k)), d1.xyz, e, inversesqrt(e));
	vec3 du = InvScale(InvScale(rd, d2.xyz, k, inversesqrt(k)), d1.xyz, e, inversesqrt(e));

	float A = dot(du, du);
	float B = dot(ou, du);
	float tc = -B / A;
	vec3 cp = ou + tc * du;

	// the radius in the direction of the ray's closest approach
	float r = d0.w;
	bool lump = d3.z >= 1.0;
	float wobble = lump ? d3.z - 1.0 : d3.z;
	float seed = d3.x;
	float amp = (lump ? 0.26 : 0.14) + wobble * 0.22;
	float tm = d3.w * (lump ? 2.6 : 1.4);
	float lc = length(cp);
	vec3 nd = lc > r * 0.001 ? cp / lc : -du * inversesqrt(A);
	float n = Noise3(nd * 1.7 + vec3(seed, seed * 1.37, tm)) * 0.65 +
	          Noise3(nd * 3.9 + vec3(seed * 0.71, tm * 1.7, seed)) * 0.35;
	float rr = r * (1.0 + amp * n);

	float disc = B * B - A * (dot(ou, ou) - rr * rr);
	if (disc <= 0.0)
		discard;
	float sq = sqrt(disc);
	float t0 = (-B - sq) / A;
	float t1 = (-B + sq) / A;
	if (t1 <= 0.0)
		discard;
	t0 = max(t0, 0.0);

	float cosF = max(dot(rd, u_ViewForward), 0.001);
	float z0 = t0 * cosF;
	vec2 uv = (gl_FragCoord.xy - u_SmallRect.xy) / u_SmallRect.zw;
	float sceneZ = SceneZ(uv);
	if (z0 > sceneZ)
		discard;

#ifdef DEPTH_PASS
	out_Color = vec4(z0, 0.0, 0.0, 0.0);
	gl_FragDepth = clamp(z0 / u_ViewInfo.y, 0.0, 1.0);
#else
	float thick = max(min(t1, sceneZ / cosF) - t0, 0.0);
	// soft at the silhouette: the half chord against the radius
	float edge = sq / (sqrt(A) * rr);
	float cov = smoothstep(0.0, 0.45, edge);
	out_Color = vec4(thick, thick * d3.y, 0.0, cov);
#endif
}
