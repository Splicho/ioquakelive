// Ambient occlusion (r_ao): ground truth ambient occlusion (GTAO, Jimenez et
// al. 2016) in screen space, after the depth prepass, before the main pass.
//
// PASS_DEPTH     the prepass depth, linear (view distance), at the trace
//                resolution: half (r_ao 1, the nearest of each 2x2) or full
//                (r_ao 2).
// PASS_DEPTH_MIP the mips of that depth, 4 more levels, for the far steps.
// PASS_TRACE     per pixel, a few slices around the view vector; on each the
//                highest horizon on both sides within a world space radius,
//                and the cosine weighted visible arc between them, against
//                a normal rebuilt from the depth.  Slice angle and step
//                jitter come from a blue noise tile, shifted every frame.
//                Out: visibility, view distance, octahedral normal.
// PASS_TEMPORAL  the last result, reprojected with the camera motion, blended
//                in where its distance agrees (disocclusions start over), and
//                clamped to the neighbourhood so moving players leave no trail.
// PASS_BLUR      separable bilateral filter: depth and normal aware.
// PASS_UPSAMPLE  to full resolution, each of the 4 nearest samples weighted by
//                how well its distance matches the pixel's; then intensity and
//                power, and the contact occlusion of the models on screen
//                (analytic spheres, full resolution, no noise, no lag).
//                Out: the occlusion the main pass multiplies its ambient by.
// PASS_SHOW      r_aoDebug: the result on screen.

uniform sampler2D u_Depth;     // the prepass depth, full resolution
uniform sampler2D u_Input;     // the pass before
uniform sampler2D u_History;   // PASS_TEMPORAL: last frame; PASS_UPSAMPLE: linear depth at trace resolution
uniform sampler2D u_Noise;     // 64x64 blue noise, two channels

uniform vec4 u_Proj;           // x: tan(fovX / 2), y: tan(fovY / 2), z: zFar / zNear, w: zFar
uniform vec4 u_TexSize;        // xy: size of u_Input, zw: size of the target
uniform vec4 u_Params;         // per pass, below
uniform vec4 u_Params2;
uniform vec4 u_PrevX;          // current view to last frame's view: rows, translation in w
uniform vec4 u_PrevY;
uniform vec4 u_PrevZ;

#define MAX_SPHERES 16
uniform vec4 u_Spheres[MAX_SPHERES];  // view space centre, radius

in vec2 var_TexCoords;
out vec4 out_Color;

#define PI 3.14159265
#define HALF_PI 1.57079633

float Linear(float d)
{
	return u_Proj.w / mix(u_Proj.z, 1.0, d);
}

// view space: x right, y up, z forward, from a point of the target (0..1)
vec3 ViewPosition(vec2 s, float z)
{
	return vec3((s * 2.0 - 1.0) * u_Proj.xy * z, z);
}

vec2 OctEncode(vec3 n)
{
	n /= abs(n.x) + abs(n.y) + abs(n.z);
	vec2 e = n.xy;
	if (n.z < 0.0)
		e = (1.0 - abs(e.yx)) * vec2(e.x >= 0.0 ? 1.0 : -1.0, e.y >= 0.0 ? 1.0 : -1.0);
	return e * 0.5 + 0.5;
}

vec3 OctDecode(vec2 e)
{
	e = e * 2.0 - 1.0;
	vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
	if (n.z < 0.0)
		n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
	return normalize(n);
}

float FastAcos(float x)
{
	float a = abs(x);
	float r = (-0.156583 * a + HALF_PI) * sqrt(1.0 - a);
	return x >= 0.0 ? r : PI - r;
}

bool IsSky(float z)
{
	return z >= u_Proj.w * 0.999;
}

#if defined(PASS_DEPTH)
// u_Params.x: 1 half resolution, 0 full
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	float z;

	if (u_Params.x > 0.5)
	{
		ivec2 q = p * 2;
		ivec2 last = textureSize(u_Depth, 0) - 1;
		float a = Linear(texelFetch(u_Depth, min(q, last), 0).r);
		float b = Linear(texelFetch(u_Depth, min(q + ivec2(1, 0), last), 0).r);
		float c = Linear(texelFetch(u_Depth, min(q + ivec2(0, 1), last), 0).r);
		float d = Linear(texelFetch(u_Depth, min(q + ivec2(1, 1), last), 0).r);
		// the nearest of the four: the same choice everywhere, so a plane
		// stays a plane (a checkerboard of nearest and farthest reads as
		// relief to the horizon search)
		z = min(min(a, b), min(c, d));
	}
	else
	{
		z = Linear(texelFetch(u_Depth, p, 0).r);
	}

	out_Color = vec4(z, 0.0, 0.0, 1.0);
}
#endif

#if defined(PASS_DEPTH_MIP)
// u_Input: the depth pyramid, its base level set to the level above this one
// u_Params.x: radius (world units)
// The mips of the depth, for the far steps of the trace (XeGTAO): the mean
// of the 2x2 below, each weighted by how near it is to the farthest of them,
// so a foreground edge does not spread over what is behind it (halos).
void main()
{
	ivec2 q = ivec2(gl_FragCoord.xy) * 2;
	ivec2 last = textureSize(u_Input, 0) - 1;
	float a = texelFetch(u_Input, min(q, last), 0).r;
	float b = texelFetch(u_Input, min(q + ivec2(1, 0), last), 0).r;
	float c = texelFetch(u_Input, min(q + ivec2(0, 1), last), 0).r;
	float d = texelFetch(u_Input, min(q + ivec2(1, 1), last), 0).r;
	float far = max(max(a, b), max(c, d));
	float range = 0.75 * u_Params.x;
	vec4 w = clamp(1.0 - (far - vec4(a, b, c, d)) / range, 0.0, 1.0);
	out_Color = vec4(dot(w, vec4(a, b, c, d)) / dot(w, vec4(1.0)), 0.0, 0.0, 1.0);
}
#endif

#if defined(PASS_TRACE)
// u_Input: the depth pyramid
// u_Params:  x radius (world units), y slices, z most steps per side, w largest radius in pixels
// u_Params2: xy noise shift of this frame, z falloff share of the radius, w mip bias:
//            a step reads mip floor(log2(its offset in pixels) - bias), 0 to 4
float Fetch(ivec2 p)
{
	return texelFetch(u_Input, clamp(p, ivec2(0), ivec2(u_TexSize.xy) - 1), 0).r;
}

vec3 Position(ivec2 p)
{
	vec2 c = clamp(vec2(p), vec2(0.0), u_TexSize.xy - 1.0);
	return ViewPosition((c + 0.5) / u_TexSize.xy, Fetch(p));
}

// a sample offset from the pixel, at the centre of the pixel it falls in;
// its depth from a coarser mip the farther it is, so the far steps stay in
// the cache.  w is 0 off screen: what is not on screen occludes nothing (the
// border pixel repeated would read as a wall at the edge of the screen).
vec4 Sample(vec2 pos, int mip)
{
	vec2 c = floor(pos) + 0.5;
	ivec2 cell = min(ivec2(c) >> mip, textureSize(u_Input, mip) - 1);
	float inside = all(greaterThanEqual(c, vec2(0.0))) && all(lessThan(c, u_TexSize.xy)) ? 1.0 : 0.0;
	return vec4(ViewPosition(c / u_TexSize.xy, texelFetch(u_Input, max(cell, ivec2(0)), mip).r), inside);
}

void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	float z = Fetch(p);

	if (IsSky(z))
	{
		out_Color = vec4(1.0, z, 0.5, 0.5);
		return;
	}

	vec3 P = ViewPosition((vec2(p) + 0.5) / u_TexSize.xy, z);

	// the normal from the depth: on each axis the neighbour closest in depth,
	// so the normal of a pixel on an edge is the one of its own surface
	vec3 pl = Position(p - ivec2(1, 0)), pr = Position(p + ivec2(1, 0));
	vec3 pd = Position(p - ivec2(0, 1)), pu = Position(p + ivec2(0, 1));
	vec3 dx = abs(pr.z - z) < abs(z - pl.z) ? pr - P : P - pl;
	vec3 dy = abs(pu.z - z) < abs(z - pd.z) ? pu - P : P - pd;
	vec3 N = normalize(cross(dx, dy));
	vec3 V = normalize(-P);
	if (dot(N, V) < 0.0)
		N = -N;

	float radius = u_Params.x;
	float pixelsPerUnit = 0.5 * u_TexSize.y / u_Proj.y;
	float radiusPixels = radius * pixelsPerUnit / z;

	if (radiusPixels < 1.0)
	{
		out_Color = vec4(1.0, z, OctEncode(N));
		return;
	}

	// past the largest radius on screen the world radius shrinks with it
	if (radiusPixels > u_Params.w)
	{
		radius *= u_Params.w / radiusPixels;
		radiusPixels = u_Params.w;
	}

	// full weight up to the start of the falloff, then a smooth step to 0
	float falloffRange = u_Params2.z * radius;
	float falloffMul = -1.0 / falloffRange;
	float falloffAdd = radius / falloffRange;

	vec2 noise = fract(texelFetch(u_Noise, p & 63, 0).rg + u_Params2.xy);

	int slices = int(u_Params.y);
	// a small radius on screen needs few steps
	int steps = int(clamp(radiusPixels / 6.0, 3.0, u_Params.z));
	float minStep = 1.3 / radiusPixels;
	float visibility = 0.0;
	vec2 center = vec2(p) + 0.5;

	for (int s = 0; s < slices; s++)
	{
		float phi = (float(s) + noise.x) / float(slices) * PI;
		vec2 omega = vec2(cos(phi), sin(phi));

		vec3 dir = vec3(omega, 0.0);
		vec3 orthoDir = dir - dot(dir, V) * V;
		vec3 axis = normalize(cross(orthoDir, V));
		vec3 projN = N - axis * dot(N, axis);
		float projNLen = length(projN);
		float cosN = clamp(dot(projN, V) / max(projNLen, 1e-4), 0.0, 1.0);
		float n = (dot(orthoDir, projN) < 0.0 ? -1.0 : 1.0) * FastAcos(cosN);

		float low0 = cos(n + HALF_PI);
		float low1 = cos(n - HALF_PI);
		float h0 = low0, h1 = low1;

		for (int j = 0; j < steps; j++)
		{
			float t = (float(j) + fract(noise.y + float(j) * 0.618034)) / float(steps);
			t = t * t + minStep;
			vec2 offset = omega * t * radiusPixels;
			int mip = int(clamp(log2(length(offset)) - u_Params2.w, 0.0, 4.0));

			vec4 s0 = Sample(center + offset, mip);
			vec4 s1 = Sample(center - offset, mip);
			vec3 d0 = s0.xyz - P;
			vec3 d1 = s1.xyz - P;
			float l0 = length(d0), l1 = length(d1);
			float c0 = dot(d0, V) / max(l0, 1e-4);
			float c1 = dot(d1, V) / max(l1, 1e-4);
			// a smooth step, not a ramp: no kink where the falloff starts or
			// ends, so the gradient out of a corner fades with no edge
			float w0 = clamp(l0 * falloffMul + falloffAdd, 0.0, 1.0);
			float w1 = clamp(l1 * falloffMul + falloffAdd, 0.0, 1.0);
			w0 = w0 * w0 * (3.0 - 2.0 * w0) * s0.w;
			w1 = w1 * w1 * (3.0 - 2.0 * w1) * s1.w;

			h0 = max(h0, mix(low0, c0, w0));
			h1 = max(h1, mix(low1, c1, w1));
		}

		// h0 is on the + side of the slice, h1 on the - side
		float a1 = FastAcos(h0);
		float a0 = -FastAcos(h1);
		a0 = n + max(a0 - n, -HALF_PI);
		a1 = n + min(a1 - n, HALF_PI);

		float sinN = sin(n);
		float arc0 = (cosN + 2.0 * a0 * sinN - cos(2.0 * a0 - n)) * 0.25;
		float arc1 = (cosN + 2.0 * a1 * sinN - cos(2.0 * a1 - n)) * 0.25;
		visibility += projNLen * (arc0 + arc1);
	}

	visibility = clamp(visibility / float(slices), 0.0, 1.0);
	out_Color = vec4(visibility, z, OctEncode(N));
}
#endif

#if defined(PASS_TEMPORAL)
// u_Params: x 1 when the history holds last frame, y weight of this frame, zw tan(fov / 2) of last frame
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec4 cur = texelFetch(u_Input, p, 0);

	if (IsSky(cur.g) || u_Params.x < 0.5)
	{
		out_Color = cur;
		return;
	}

	vec3 P = ViewPosition((vec2(p) + 0.5) / u_TexSize.xy, cur.g);
	vec4 P4 = vec4(P, 1.0);
	vec3 prev = vec3(dot(u_PrevX, P4), dot(u_PrevY, P4), dot(u_PrevZ, P4));

	float alpha = 1.0;
	float history = cur.r;

	if (prev.z > 1.0)
	{
		vec2 uv = prev.xy / (prev.z * u_Params.zw) * 0.5 + 0.5;
		if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThan(uv, vec2(1.0))))
		{
			vec4 h = texelFetch(u_History, ivec2(uv * u_TexSize.xy), 0);
			if (abs(h.g - prev.z) < 0.04 * prev.z + 2.0)
			{
				// the neighbourhood of this frame bounds what the history may say
				float lo = cur.r, hi = cur.r;
				for (int y = -1; y <= 1; y++)
				for (int x = -1; x <= 1; x++)
				{
					float a = texelFetch(u_Input, clamp(p + ivec2(x, y), ivec2(0), ivec2(u_TexSize.xy) - 1), 0).r;
					lo = min(lo, a);
					hi = max(hi, a);
				}
				history = clamp(h.r, lo - 0.1, hi + 0.1);
				alpha = u_Params.y;
			}
		}
	}

	out_Color = vec4(mix(history, cur.r, alpha), cur.gba);
}
#endif

#if defined(PASS_BLUR)
// u_Params: xy direction, z radius in pixels
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec4 c = texelFetch(u_Input, p, 0);

	if (IsSky(c.g))
	{
		out_Color = c;
		return;
	}

	vec3 Nc = OctDecode(c.ba);
	ivec2 dir = ivec2(u_Params.xy);
	int radius = int(u_Params.z);
	float sum = c.r, weight = 1.0;

	for (int i = -radius; i <= radius; i++)
	{
		if (i == 0)
			continue;
		vec4 s = texelFetch(u_Input, clamp(p + dir * i, ivec2(0), ivec2(u_TexSize.xy) - 1), 0);
		float fi = float(i);
		float w = exp(-fi * fi / (0.5 * float(radius * radius) + 0.5));
		w *= clamp(1.0 - abs(s.g - c.g) / (c.g * 0.02 * (1.0 + abs(fi))), 0.0, 1.0);
		float nd = max(dot(Nc, OctDecode(s.ba)), 0.0);
		nd *= nd;
		w *= nd * nd;
		sum += s.r * w;
		weight += w;
	}

	out_Color = vec4(sum / weight, c.gba);
}
#endif

#if defined(PASS_UPSAMPLE)
// u_Params:  x intensity, y power, z number of spheres, w contact strength
// u_Params2: x 2 when the trace ran at half resolution, 1 at full
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	float z = Linear(texelFetch(u_Depth, p, 0).r);

	if (IsSky(z))
	{
		out_Color = vec4(1.0);
		return;
	}

	float ao;
	vec3 N;

	if (u_Params2.x > 1.5)
	{
		vec2 hp = (vec2(p) + 0.5) * 0.5 - 0.5;
		ivec2 base = ivec2(floor(hp));
		vec2 f = hp - vec2(base);
		ivec2 last = ivec2(u_TexSize.xy) - 1;
		float sum = 0.0, weight = 0.0, best = 1e9;
		vec2 bestN = vec2(0.5);

		for (int i = 0; i < 4; i++)
		{
			ivec2 o = ivec2(i & 1, i >> 1);
			vec4 s = texelFetch(u_Input, clamp(base + o, ivec2(0), last), 0);
			float bil = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
			float dz = abs(s.g - z) / z;
			float w = (bil + 0.001) / (0.002 + dz);
			sum += s.r * w;
			weight += w;
			if (dz < best)
			{
				best = dz;
				bestN = s.ba;
			}
		}
		ao = sum / weight;
		N = OctDecode(bestN);
	}
	else
	{
		vec4 s = texelFetch(u_Input, p, 0);
		ao = s.r;
		N = OctDecode(s.ba);
	}

	ao = 1.0 - (1.0 - ao) * u_Params.x;
	ao = pow(clamp(ao, 0.0, 1.0), u_Params.y);

	// contact occlusion of the models on screen: the cosine weighted solid
	// angle of a sphere, faded out at four radii
	vec3 P = ViewPosition((vec2(p) + 0.5) / u_TexSize.zw, z);
	int spheres = int(u_Params.z);
	float contact = 1.0;
	for (int i = 0; i < MAX_SPHERES; i++)
	{
		if (i >= spheres)
			break;
		vec3 d = u_Spheres[i].xyz - P;
		float r = u_Spheres[i].w;
		float l2 = dot(d, d);
		float l = sqrt(l2);
		if (l > 4.0 * r || l < 1e-3)
			continue;
		float nl = dot(N, d) / l;
		float occ = clamp(nl * r * r / max(l2, r * r), 0.0, 1.0);
		occ *= clamp(2.0 - l / (2.0 * r), 0.0, 1.0);
		contact *= 1.0 - occ * u_Params.w;
	}

	out_Color = vec4(ao * clamp(contact, 0.0, 1.0), 0.0, 0.0, 1.0);
}
#endif

#if defined(PASS_SHOW)
void main()
{
	float ao = texelFetch(u_Input, ivec2(gl_FragCoord.xy), 0).r;
	out_Color = vec4(vec3(ao), 1.0);
}
#endif
