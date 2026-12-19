// Liquid gore (tr_fluid.c): a gaussian volume of blood mist, integrated
// along the eye ray up to the scene, so it thins against walls and floors
// instead of cutting through them and has depth when the camera moves.
// The integral is analytic; its density is broken up by 3D noise at the
// ray's closest approach, and HIGH_QUALITY marches it instead, with the
// noise at every step (fewer steps on a short chord).  Premultiplied into
// the half resolution mist target.

uniform sampler3D u_Noise;   // tileable value noise, an octave in each of r, g, b (tr_fluid.c)

in vec3 var_World;
flat in vec4 var_Center;
flat in vec4 var_Color;
flat in vec4 var_Info;

out vec4 out_Color;

// three octaves of value noise, -1..1: the tile holds 16 cells of the first.
// Filtering smooths the finer octaves (2 and 1 texels a cell): each is scaled
// back to the spread of the hashed noise it replaces (std 0.37 an octave), so
// weights 0.55, 0.3, 0.15 times 1.06, 1.18, 1.18
float Fbm3(vec3 p)
{
	vec3 n = texture(u_Noise, p * 0.0625).rgb;
	return dot(n, vec3(1.165, 0.708, 0.353)) - 1.113;
}

float Erf(float x)
{
	float x2 = x * x;
	float a = 0.147;
	return sign(x) * sqrt(1.0 - exp(-x2 * (1.2732395 + a * x2) / (1.0 + a * x2)));
}

void main()
{
	vec2 uv = (gl_FragCoord.xy - u_SmallRect.xy) / u_SmallRect.zw;
	vec3 rd = normalize(var_World - u_ViewOrigin);
	float cosF = max(dot(rd, u_ViewForward), 0.001);
	float tScene = SceneZ(uv) / cosF;

	vec3 oc = var_Center.xyz - u_ViewOrigin;
	float s = var_Center.w * 0.42;
	float tc = dot(oc, rd);
	float b2 = max(dot(oc, oc) - tc * tc, 0.0);
	float g = exp(-b2 / (2.0 * s * s));
	if (g < 0.003)
		discard;

	float t0 = max(tc - 3.0 * s, 1.0);
	float t1 = min(tc + 3.0 * s, tScene);
	if (t1 <= t0)
		discard;

	bool water = var_Info.y > 0.5;
	// FX-32: dye in water (look 1) is torn into wisps and strands, not a ball
	bool wisps = water && var_Info.w > 0.5;
	float seed = var_Info.x;
	float age = var_Info.z;
	float freq = (water ? (wisps ? 0.075 : 0.05) : 0.08) * 12.0 / max(s, 4.0);
	vec3 drift = vec3(0.0, 0.0, -age * (water ? 0.15 : 0.35)) + seed;

#ifdef HIGH_QUALITY
	// about one step per 0.6 sigma of chord: a ray through the middle takes
	// 10, one that only grazes the puff or ends on a wall close behind far fewer
	int steps = int(clamp(ceil((t1 - t0) / (0.6 * s)), 4.0, 10.0));
	float dt = (t1 - t0) / float(steps);
	float sum = 0.0;
	for (int i = 0; i < steps; i++)
	{
		float t = t0 + (float(i) + 0.5) * dt;
		vec3 p = u_ViewOrigin + rd * t;
		vec3 q = p - var_Center.xyz;
		float dens = exp(-dot(q, q) / (2.0 * s * s));
		float n = Fbm3(p * freq + drift);
		dens *= wisps ? clamp(0.2 + 2.1 * n, 0.0, 2.4) : clamp(0.45 + 1.5 * n, 0.0, 2.2);
		sum += dens * dt;
	}
	float integral = sum;
#else
	float k = 0.70710678 / s;
	float integral = g * s * 1.2533141 * (Erf((t1 - tc) * k) - Erf((t0 - tc) * k));
	vec3 pc = u_ViewOrigin + rd * clamp(tc, t0, t1);
	float n = Fbm3(pc * freq + drift);
	integral *= wisps ? clamp(0.3 + 1.8 * n, 0.03, 2.2) : clamp(0.5 + 1.25 * n, 0.05, 2.0);
#endif

	// a ray through the middle of a puff of density 1 gets about 2.5
	float tau = var_Color.a * integral / s;
	float a = 1.0 - exp(-tau);
	if (a < 0.002)
		discard;
	out_Color = vec4(var_Color.rgb * a, a);
}
