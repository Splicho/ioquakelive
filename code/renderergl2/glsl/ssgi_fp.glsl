// Screen space indirect light (r_ssgi): one bounce of the light on screen,
// gathered in the post process of a frame and added by the main pass of the
// next one to the diffuse light of the surfaces (tr_ssgi.c).
//
// The gather runs at half resolution (a quarter at r_ssgiQuality 0), the
// low resolution below.
//
// PASS_GEO      low resolution: the view distance (the nearest of a 2x2 of
//               the scene depth) and the view space normal rebuilt from
//               the depth, on each axis from the neighbour closest in depth.
// PASS_TRACE    low resolution, horizon based (like GTAO, r_ao): a few
//               slices per pixel; on each side of a slice the steps walk out
//               to a world space radius, and every step that raises the
//               horizon lights the arc it newly covers with the colour of
//               the frame there (a mip as wide as the step).  What lies
//               under the horizon, behind something nearer, gives nothing:
//               no light through walls.  The arcs are weighted by the cosine
//               of the receiver, the surface that sends must face it, steps
//               off screen give nothing and those near the edge fade out.
//               Out: rgb the irradiance over pi, a the view distance.
// PASS_TEMPORAL a 3x3 depth aware filter of the trace, blended into last
//               frame's result reprojected with the camera (or r_taa's
//               motion buffer), where the distance agrees, clamped to the
//               neighbourhood.
// PASS_UPSAMPLE full resolution: each of the 4 nearest low resolution
//               samples weighted by how well its distance matches the
//               pixel's; times r_ssgiStrength.  What the main pass reads.
// PASS_SHOW     r_ssgiDebug 1: the indirect light alone.

uniform sampler2D u_Depth;     // the scene depth, full resolution
uniform sampler2D u_Geo;       // low resolution: xyz view space normal, w view distance
uniform sampler2D u_Light;     // low resolution: the lit frame, with mips
uniform sampler2D u_Input;     // the pass before
uniform sampler2D u_History;   // PASS_TEMPORAL: last frame's result
uniform sampler2D u_Motion;    // PASS_TEMPORAL: r_taa's motion buffer, full resolution

uniform vec4 u_Proj;           // x: tan(fovX / 2), y: tan(fovY / 2), z: zFar / zNear, w: zFar
uniform vec4 u_TexSize;        // xy: size of the low resolution targets, zw: full resolution
uniform vec4 u_Params;         // per pass, below
uniform vec4 u_Params2;
uniform vec4 u_PrevX;          // current view to last frame's view: rows, translation in w
uniform vec4 u_PrevY;
uniform vec4 u_PrevZ;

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

bool IsSky(float z)
{
	return z >= u_Proj.w * 0.999;
}

float FastAcos(float x)
{
	float a = abs(x);
	float r = (-0.156583 * a + HALF_PI) * sqrt(1.0 - a);
	return x >= 0.0 ? r : PI - r;
}

// interleaved gradient noise
float Dither(vec2 p)
{
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

#if defined(PASS_GEO)
// u_Params: x full resolution pixels per low resolution pixel (2 or 4)
vec3 FullPosition(ivec2 t)
{
	ivec2 c = clamp(t, ivec2(0), ivec2(u_TexSize.zw) - 1);
	return ViewPosition((vec2(c) + 0.5) / u_TexSize.zw, Linear(texelFetch(u_Depth, c, 0).r));
}

void main()
{
	ivec2 last = ivec2(u_TexSize.zw) - 1;
	int scale = int(u_Params.x);
	// the 2x2 at the middle of the pixel's block
	ivec2 q = min(ivec2(gl_FragCoord.xy) * scale + (scale - 2) / 2, last);
	ivec2 best = q;
	float z = Linear(texelFetch(u_Depth, q, 0).r);

	// the nearest of the four: the same choice everywhere, so a plane stays
	// a plane
	for (int i = 1; i < 4; i++)
	{
		ivec2 o = min(q + ivec2(i & 1, i >> 1), last);
		float zi = Linear(texelFetch(u_Depth, o, 0).r);
		if (zi < z)
		{
			z = zi;
			best = o;
		}
	}

	if (IsSky(z))
	{
		out_Color = vec4(0.0, 0.0, -1.0, z);
		return;
	}

	vec3 P = ViewPosition((vec2(best) + 0.5) / u_TexSize.zw, z);
	vec3 pl = FullPosition(best - ivec2(1, 0)), pr = FullPosition(best + ivec2(1, 0));
	vec3 pd = FullPosition(best - ivec2(0, 1)), pu = FullPosition(best + ivec2(0, 1));
	vec3 dx = abs(pr.z - z) < abs(z - pl.z) ? pr - P : P - pl;
	vec3 dy = abs(pu.z - z) < abs(z - pd.z) ? pu - P : P - pd;
	vec3 N = normalize(cross(dx, dy));
	if (dot(N, P) > 0.0)
		N = -N;

	out_Color = vec4(N, z);
}
#endif

#if defined(PASS_TRACE)
// u_Params:  x radius (world units), y slices, z most steps per side, w largest radius in pixels
// u_Params2: xy noise shift of this frame, z unused, w the exposure the frame
//            is shown with, the part known on the CPU (see ScreenExposure)
// u_Levels   the tone mapping's levels (tonemap_fp.glsl): g holds the
//            average level the tone mapper exposes the frame by
// u_Tone     x: that average level's linear value over the white point's,
//            yz: the auto exposure range, w: 1 when u_Levels is read, 0
//            when u_Params2.w is all of the exposure (no tone mapping)
uniform sampler2D u_Levels;
uniform vec4 u_Tone;

// The frame times this is what the screen shows, 1 white: the exposure
// tonemap_fp.glsl applies (with r_autoExposure it follows the scene, from
// 0.06 to 1 under the cine preset), over its white point.
float ScreenExposure()
{
	if (u_Tone.w <= 0.0)
		return u_Params2.w;
	float logAvg = clamp(texelFetch(u_Levels, ivec2(0), 0).g * 20.0 - 10.0, -u_Tone.z, -u_Tone.y);
	return u_Params2.w * u_Tone.x * exp2(-logAvg);
}

// the brightest the frame is taken to be on screen (times white), against
// stray HDR values
#define MAX_LIGHT 32.0
// how much more than its colour a pixel near white on screen sends
#define EMISSIVE 3.0

// How much of its colour a pixel of the frame sends, from its brightness on
// screen.  Dim pixels send less: what the bounce itself lit in a dark corner
// feeds little back into the next frame.  Pixels near white on screen (fire,
// explosions, lava, lamps) send more, as emitters do: the bounce is of them.
// The part that grows with the light never passes 1 and the extra is
// bounded, so the loop through the next frame stays below the strength
// times the albedo.
float Emission(float luma)
{
	return luma / (luma + 0.05) + EMISSIVE * smoothstep(0.4, 0.9, luma) / max(luma, 1.0);
}

// GTAO's cosine weighted arc between the view vector and the angle h (in
// the slice, from the view vector, n the angle of the projected normal)
float Arc(float h, float n, float cosN, float sinN)
{
	return (cosN + 2.0 * h * sinN - cos(2.0 * h - n)) * 0.25;
}

void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec4 g = texelFetch(u_Geo, p, 0);
	float z = g.w;

	if (IsSky(z))
	{
		out_Color = vec4(0.0, 0.0, 0.0, z);
		return;
	}

	vec2 center = vec2(p) + 0.5;
	vec3 P = ViewPosition(center / u_TexSize.xy, z);
	vec3 N = normalize(g.xyz);
	vec3 V = normalize(-P);

	float radius = u_Params.x;
	float pixelsPerUnit = 0.5 * u_TexSize.y / u_Proj.y;
	float radiusPixels = radius * pixelsPerUnit / z;

	if (radiusPixels < 2.0)
	{
		out_Color = vec4(0.0, 0.0, 0.0, z);
		return;
	}

	// past the largest radius on screen the world radius shrinks with it
	if (radiusPixels > u_Params.w)
	{
		radius *= u_Params.w / radiusPixels;
		radiusPixels = u_Params.w;
	}

	// full weight over the inner 60% of the radius, then a smooth step to 0
	float invFalloff = 1.0 / (0.4 * radius);

	float noiseA = fract(Dither(gl_FragCoord.xy) + u_Params2.x);
	float noiseB = fract(Dither(gl_FragCoord.xy + vec2(23.0, 41.0)) + u_Params2.y);

	int slices = int(u_Params.y);
	// a small radius on screen needs few steps
	int steps = int(clamp(radiusPixels / 4.0, 2.0, u_Params.z));
	float minStep = 1.0 / radiusPixels;
	vec3 light = vec3(0.0);
	float exposure = max(ScreenExposure(), 1e-4);
	float maxLight = MAX_LIGHT / exposure;

	for (int s = 0; s < slices; s++)
	{
		float phi = (float(s) + noiseA) / float(slices) * PI;
		vec2 omega = vec2(cos(phi), sin(phi));

		vec3 dir = vec3(omega, 0.0);
		vec3 orthoDir = dir - dot(dir, V) * V;
		vec3 axis = normalize(cross(orthoDir, V));
		vec3 projN = N - axis * dot(N, axis);
		float projNLen = length(projN);
		float cosN = clamp(dot(projN, V) / max(projNLen, 1e-4), 0.0, 1.0);
		float n = (dot(orthoDir, projN) < 0.0 ? -1.0 : 1.0) * FastAcos(cosN);
		float sinN = sin(n);
		vec3 sliceLight = vec3(0.0);

		for (int side = 0; side < 2; side++)
		{
			float sgn = side == 0 ? 1.0 : -1.0;
			// the horizon starts on the tangent plane and only rises
			float h = n + sgn * HALF_PI;
			float arcH = Arc(h, n, cosN, sinN);

			for (int j = 0; j < steps; j++)
			{
				float f = (float(j) + fract(noiseB + float(j) * 0.618034)) / float(steps);
				// steps grow along the slice: fine near the pixel, coarse far away
				float spacing = 2.0 * f / float(steps) * radiusPixels;
				float t = f * f + minStep;
				vec2 pos = center + omega * (sgn * t * radiusPixels);

				// what is not on screen gives nothing and hides nothing
				if (any(lessThan(pos, vec2(0.0))) || any(greaterThanEqual(pos, u_TexSize.xy)))
					break;

				vec2 c = floor(pos) + 0.5;
				vec4 sg = texelFetch(u_Geo, ivec2(c), 0);
				vec3 d = ViewPosition(c / u_TexSize.xy, sg.w) - P;
				float len = length(d);
				float w = clamp((radius - len) * invFalloff, 0.0, 1.0);

				if (w <= 0.0 || len < 1e-3)
					continue;
				d /= len;

				float theta = sgn * FastAcos(clamp(dot(d, V), -1.0, 1.0));
				// under the horizon: hidden by what is nearer
				if (sgn * (h - theta) <= 0.0)
					continue;

				w = w * w * (3.0 - 2.0 * w);
				float hNew = mix(h, theta, w);
				float arcNew = Arc(hNew, n, cosN, sinN);

				// the surface there must face this one; near the screen edge
				// its light fades, so what leaves the screen does not pop
				float facing = smoothstep(-0.05, 0.25, -dot(sg.xyz, d));
				vec2 suv = c / u_TexSize.xy;
				float edge = min(min(suv.x, 1.0 - suv.x), min(suv.y, 1.0 - suv.y));
				// past the light's last mip the texture clamps the level
				float lod = log2(max(spacing, 1.0));
				vec3 L = min(textureLod(u_Light, suv, lod).rgb, vec3(maxLight));
				L *= Emission(dot(L, vec3(0.299, 0.587, 0.114)) * exposure);

				sliceLight += L * (max(arcH - arcNew, 0.0) * facing * smoothstep(0.0, 0.06, edge));
				h = hNew;
				arcH = arcNew;
			}
		}

		light += sliceLight * projNLen;
	}

	light /= float(slices);
	// NaN and negative guard: whatever the frame held, the result is light
	light = max(light, vec3(0.0));
	if (any(notEqual(light, light)))
		light = vec3(0.0);

	out_Color = vec4(light, z);
}
#endif

#if defined(PASS_TEMPORAL)
// u_Params:  x 1 when the history holds last frame, y weight of this frame,
//            z 1 to follow r_taa's motion buffer, w full resolution pixels per
//            low resolution pixel
// u_Params2: xy tan(fov / 2) of last frame
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 last = ivec2(u_TexSize.xy) - 1;
	vec4 c = texelFetch(u_Input, p, 0);
	float z = c.a;

	if (IsSky(z))
	{
		out_Color = vec4(0.0, 0.0, 0.0, z);
		return;
	}

	// a small depth aware filter of this frame's trace, and its range
	vec3 sum = c.rgb, lo = c.rgb, hi = c.rgb;
	float weight = 1.0;

	for (int y = -1; y <= 1; y++)
	for (int x = -1; x <= 1; x++)
	{
		if (x == 0 && y == 0)
			continue;
		vec4 s = texelFetch(u_Input, clamp(p + ivec2(x, y), ivec2(0), last), 0);
		float w = clamp(1.0 - abs(s.a - z) / (0.03 * z + 2.0), 0.0, 1.0);
		w *= (x == 0 || y == 0) ? 0.6 : 0.35;
		sum += s.rgb * w;
		weight += w;
		if (w > 0.0)
		{
			lo = min(lo, s.rgb);
			hi = max(hi, s.rgb);
		}
	}

	vec3 cur = sum / weight;
	vec3 history = cur;
	float alpha = 1.0;

	if (u_Params.x > 0.5)
	{
		vec2 uv = (vec2(p) + 0.5) / u_TexSize.xy;
		vec4 P4 = vec4(ViewPosition(uv, z), 1.0);
		vec3 prev = vec3(dot(u_PrevX, P4), dot(u_PrevY, P4), dot(u_PrevZ, P4));
		float tolerance = 0.05 * prev.z + 4.0;
		vec2 prevUv = prev.xy / (max(prev.z, 1e-3) * u_Params2.xy) * 0.5 + 0.5;

		if (u_Params.z > 0.5)
		{
			// r_taa knows how the entities moved; their distance changed too
			vec4 m = texelFetch(u_Motion, min(p * int(u_Params.w), ivec2(u_TexSize.zw) - 1), 0);
			if (m.b > 0.25)
			{
				prevUv = uv - m.rg;
				tolerance = 0.2 * prev.z + 16.0;
			}
		}

		if (prev.z > 1.0 && all(greaterThanEqual(prevUv, vec2(0.0))) && all(lessThan(prevUv, vec2(1.0))))
		{
			vec4 h = texelFetch(u_History, ivec2(prevUv * u_TexSize.xy), 0);
			if (abs(h.a - prev.z) < tolerance)
			{
				history = clamp(h.rgb, lo * 0.75, hi * 1.25 + 0.01);
				alpha = u_Params.y;
			}
		}
	}

	out_Color = vec4(mix(history, cur, alpha), z);
}
#endif

#if defined(PASS_UPSAMPLE)
// u_Params: x strength, y full resolution pixels per low resolution pixel
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	float z = Linear(texelFetch(u_Depth, p, 0).r);

	if (IsSky(z))
	{
		out_Color = vec4(0.0);
		return;
	}

	vec2 hp = (vec2(p) + 0.5) / u_Params.y - 0.5;
	ivec2 base = ivec2(floor(hp));
	vec2 f = hp - vec2(base);
	ivec2 last = ivec2(u_TexSize.xy) - 1;
	vec3 sum = vec3(0.0);
	float weight = 0.0;

	for (int i = 0; i < 4; i++)
	{
		ivec2 o = ivec2(i & 1, i >> 1);
		vec4 s = texelFetch(u_Input, clamp(base + o, ivec2(0), last), 0);
		float bil = (o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y);
		float dz = abs(s.a - z) / z;
		float w = (bil + 0.001) / (0.002 + dz);
		sum += s.rgb * w;
		weight += w;
	}

	out_Color = vec4(sum / weight * u_Params.x, 1.0);
}
#endif

#if defined(PASS_SHOW)
void main()
{
	out_Color = vec4(texelFetch(u_Input, ivec2(gl_FragCoord.xy), 0).rgb, 1.0);
}
#endif
