// Smoke over lava: a murky haze that hangs over the pools, thick and lit
// orange from below just over the surface, thinner and darker higher up.
//
// A short ray march along each pixel's view ray, through the part of each
// box of hot air in front of what the pixel sees (scene depth).  The density
// falls with height and towards the box's sides, and slow rising billows
// (value noise, read from a 3D texture that repeats every 32 cells of the
// noise; hashed here when there is none) keep it from looking like a flat
// gradient.  Pixels it leaves all but untouched are dropped.  Drawn with
// ONE, ONE_MINUS_SRC_ALPHA in the scene-referred image: rgb is the light the
// smoke adds, alpha how much of the scene it hides.

#define MAX_VOLUMES 16
#define STEPS 7

uniform sampler2D u_ScreenDepthMap;
#if __VERSION__ >= 130
#ifdef GL_ES
precision mediump sampler3D;
#endif
uniform sampler3D u_NoiseMap;      // the value noise, 4 texels to a cell, repeating every 32 cells
#define NOISE_MAP
#endif

uniform vec4      u_ViewInfo;      // x: zFar / zNear, y: zFar, z: time
uniform vec4      u_EffectRect;    // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_EffectParams;  // x: number of boxes, y: 1 to read the noise from u_NoiseMap
uniform vec3      u_ViewOrigin;
uniform vec3      u_ViewForward;
uniform vec3      u_ViewLeft;      // scaled by tan(fovX / 2)
uniform vec3      u_ViewUp;        // scaled by tan(fovY / 2)

// Per box, column 0: mins (z: the lava surface), height of the hot air;
// column 1: maxs, smoke density; column 2: glow colour, soft edge.
uniform mat4      u_Volumes[MAX_VOLUMES];

varying vec2      var_TexCoords;

float ViewDistance(vec2 uv)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, texture2D(u_ScreenDepthMap, uv).r);
}

vec2 Slab(vec3 o, vec3 d, vec3 lo, vec3 hi)
{
	vec3 inv = 1.0 / d;
	vec3 a = (lo - o) * inv;
	vec3 b = (hi - o) * inv;
	vec3 n = min(a, b);
	vec3 f = max(a, b);
	return vec2(max(max(n.x, n.y), n.z), min(min(f.x, f.y), f.z));
}

float Hash(vec3 p)
{
	p = fract(p * 0.3183099 + 0.1);
	p *= 17.0;
	return fract(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float Noise(vec3 x)
{
	vec3 i = floor(x);
	vec3 f = fract(x);
	f = f * f * (3.0 - 2.0 * f);
	return mix(mix(mix(Hash(i + vec3(0.0, 0.0, 0.0)), Hash(i + vec3(1.0, 0.0, 0.0)), f.x),
	               mix(Hash(i + vec3(0.0, 1.0, 0.0)), Hash(i + vec3(1.0, 1.0, 0.0)), f.x), f.y),
	           mix(mix(Hash(i + vec3(0.0, 0.0, 1.0)), Hash(i + vec3(1.0, 0.0, 1.0)), f.x),
	               mix(Hash(i + vec3(0.0, 1.0, 1.0)), Hash(i + vec3(1.0, 1.0, 1.0)), f.x), f.y), f.z);
}

void main()
{
	vec2  uv  = var_TexCoords;
	vec2  ndc = (uv - u_EffectRect.xy) * u_EffectRect.zw * 2.0 - 1.0;
	vec3  ray = u_ViewForward - u_ViewLeft * ndc.x + u_ViewUp * ndc.y;
	ray += vec3(equal(ray, vec3(0.0))) * 1.0e-5;
	float rayLen = length(ray);
	float z = ViewDistance(uv);
	int   count = int(u_EffectParams.x + 0.5);
	float t = u_ViewInfo.z;
	bool  noiseMap = u_EffectParams.y > 0.5;

	// Interleaved gradient noise: a different start in each pixel turns the
	// banding of few steps into fine grain.
	float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));

	vec3  light = vec3(0.0);
	float trans = 1.0;

	for (int i = 0; i < MAX_VOLUMES; i++)
	{
		if (i >= count)
			break;

		vec4  c0 = u_Volumes[i][0];
		vec4  c1 = u_Volumes[i][1];
		vec3  glow = u_Volumes[i][2].rgb;
		float soft = max(u_Volumes[i][2].w, 1.0);
		float height = max(c0.w, 1.0);

		vec2 span = Slab(u_ViewOrigin, ray, c0.xyz, c1.xyz);
		span.x = max(span.x, 0.0);
		span.y = min(span.y, z);
		if (span.y <= span.x)
			continue;

		float ds = (span.y - span.x) * rayLen / float(STEPS);
		// Extinction per unit at the surface, for density 1: about half the
		// light is gone after 220 units of the thickest smoke.
		float sigma = c1.w * 0.0032;

		for (int k = 0; k < STEPS; k++)
		{
			vec3  p = u_ViewOrigin + ray * mix(span.x, span.y, (float(k) + jitter) / float(STEPS));
			float h = clamp((p.z - c0.z) / height, 0.0, 1.0);
			vec2  edge = min(p.xy - c0.xy, c1.xy - p.xy);
			float d = exp(-h * 2.2) * (1.0 - h) * smoothstep(0.0, soft, min(edge.x, edge.y));

			// Rising, slowly turning billows.
			vec3  q = p / 96.0 - vec3(0.0, 0.0, t * 0.22);
			float v;
#ifdef NOISE_MAP
			if (noiseMap)
				v = texture(u_NoiseMap, q * (1.0 / 32.0)).r;
			else
#endif
				v = Noise(q);
			float n = v * 0.7 + 0.15 + 0.15 * sin(dot(q, vec3(2.3, 1.9, 2.9)) + t * 0.4);
			d *= smoothstep(0.18, 0.85, n) * 1.6 + 0.15;

			float a = 1.0 - exp(-sigma * d * ds);

			// Lit by the lava under it: a dull orange just over the surface,
			// brown-grey soot higher up.  Mostly it hides what is behind it.
			float lit = exp(-h * 4.0);
			vec3  col = glow * (0.02 + 0.3 * lit) + vec3(0.014, 0.011, 0.010);

			light += trans * a * col;
			trans *= 1.0 - a;
		}
	}

	// Next to nothing: leave the pixel alone.
	if (trans > 0.998)
		discard;

	// However far one looks through it, the scene still shows: a long view
	// along the surface becomes thick haze, not a wall.
	float alpha = 1.0 - trans;
	float capped = min(alpha, 0.75);
	gl_FragColor = vec4(light * (alpha > 0.0 ? capped / alpha : 0.0), capped);
}
