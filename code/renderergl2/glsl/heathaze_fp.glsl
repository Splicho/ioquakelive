// Heat haze: the hot air over lava bends what is seen through it.
//
// Each pixel's view ray, from the camera to what it hits (scene depth), is
// cut to the part inside each box of hot air.  Along that part the heat is
// summed: full at the lava surface, falling to nothing at the top of the box
// and softly at its sides.  That sum says how far the image moves; slow
// ripples rising through the air, anchored in the world where the heat is,
// say which way.  Only air in front of what the pixel sees counts, so a
// player standing before the lava, or the view weapon, is not bent; nor is
// anything fetched from them.

#define MAX_VOLUMES 16
#define STEPS 5

uniform sampler2D u_TextureMap;
uniform sampler2D u_ScreenDepthMap;

uniform vec2      u_InvTexRes;
uniform vec4      u_ViewInfo;      // x: zFar / zNear, y: zFar, z: time
uniform vec4      u_EffectRect;    // xy: viewport origin in texture space, zw: 1 / viewport size
uniform vec4      u_EffectParams;  // x: number of boxes, y: largest push in pixels, z: viewport height
uniform vec3      u_ViewOrigin;
uniform vec3      u_ViewForward;
uniform vec3      u_ViewLeft;      // scaled by tan(fovX / 2)
uniform vec3      u_ViewUp;        // scaled by tan(fovY / 2)

// Per box, column 0: mins (z: the lava surface), height of the hot air;
// column 1: maxs, strength; column 2: colour (unused here), soft edge.
uniform mat4      u_Volumes[MAX_VOLUMES];

varying vec2      var_TexCoords;

float ViewDistance(vec2 uv)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, texture2D(u_ScreenDepthMap, uv).r);
}

// Where along the ray (in view depth units) it enters and leaves a box.
vec2 Slab(vec3 o, vec3 d, vec3 lo, vec3 hi)
{
	vec3 inv = 1.0 / d;
	vec3 a = (lo - o) * inv;
	vec3 b = (hi - o) * inv;
	vec3 n = min(a, b);
	vec3 f = max(a, b);
	return vec2(max(max(n.x, n.y), n.z), min(min(f.x, f.y), f.z));
}

void main()
{
	vec2  uv  = var_TexCoords;
	vec2  ndc = (uv - u_EffectRect.xy) * u_EffectRect.zw * 2.0 - 1.0;
	vec3  ray = u_ViewForward - u_ViewLeft * ndc.x + u_ViewUp * ndc.y;
	// Keep the ray's components away from zero for the slab test.
	ray += vec3(equal(ray, vec3(0.0))) * 1.0e-5;
	float rayLen = length(ray);
	float z = ViewDistance(uv);
	int   count = int(u_EffectParams.x + 0.5);
	float t = u_ViewInfo.z;

	float heat = 0.0;     // heat summed along the ray, ~1 for 128 units of air at the surface
	float front = 1.0e9;  // nearest view depth where hot air starts
	vec3  centre = vec3(0.0);
	float weight = 0.0;

	for (int i = 0; i < MAX_VOLUMES; i++)
	{
		if (i >= count)
			break;

		vec4  c0 = u_Volumes[i][0];
		vec4  c1 = u_Volumes[i][1];
		float soft = max(u_Volumes[i][2].w, 1.0);
		float height = max(c0.w, 1.0);

		vec2 span = Slab(u_ViewOrigin, ray, c0.xyz, c1.xyz);
		span.x = max(span.x, 0.0);
		span.y = min(span.y, z);
		if (span.y <= span.x)
			continue;

		float ds = (span.y - span.x) * rayLen / float(STEPS);
		float sum = 0.0;
		for (int k = 0; k < STEPS; k++)
		{
			vec3  p = u_ViewOrigin + ray * mix(span.x, span.y, (float(k) + 0.5) / float(STEPS));
			float h = clamp((p.z - c0.z) / height, 0.0, 1.0);
			float d = (1.0 - h);
			d *= d * d;
			vec2  edge = min(p.xy - c0.xy, c1.xy - p.xy);
			d *= smoothstep(0.0, soft, min(edge.x, edge.y));
			sum += d;
			centre += p * d;
			weight += d;
		}
		heat += sum * ds * c1.w / 128.0;
		front = min(front, span.x);
	}

	vec2 offset = vec2(0.0);

	if (weight > 1.0e-4 && heat > 1.0e-3)
	{
		centre /= weight;

		// Ripples of hot air rising from the lava: world-anchored, so they
		// stay put when the camera turns, and slow.  Mostly sideways wobble,
		// with some vertical squeeze, as heat haze reads.
		vec3  q = centre / 22.0;
		float rise = t * 1.9;
		vec2  wobble;
		wobble.x = sin(q.x * 1.3 + q.z * 0.9 - rise * 1.7 + sin(q.y * 0.7 + t * 0.6) * 1.5)
		         + 0.6 * sin((q.y - q.x) * 2.3 + q.z * 1.7 - rise * 2.9)
		         + 0.3 * sin((q.x + q.y) * 4.1 - q.z * 3.3 - rise * 4.3);
		wobble.y = sin(q.z * 1.5 + q.y * 1.1 - rise * 2.1 + sin(q.x * 0.8 - t * 0.5) * 1.5)
		         + 0.5 * sin((q.x + q.z) * 2.6 - rise * 3.4);
		wobble *= vec2(0.55, 0.4);

		// More heat, more bend, up to the cap; air near the camera (less
		// than a few units of it) never adds up to much.
		float amount = 1.0 - exp(-heat * 1.6);
		amount *= smoothstep(16.0, 48.0, z);
		vec2  push = wobble * amount * u_EffectParams.y;

		vec2 inset = 0.5 * u_InvTexRes;
		vec2 moved = clamp(uv + push * u_InvTexRes,
		                   u_EffectRect.xy + inset, u_EffectRect.xy + 1.0 / u_EffectRect.zw - inset);

		// Fetch only from something behind the hot air.
		offset = (moved - uv) * clamp((ViewDistance(moved) - front) / 16.0 + 1.0, 0.0, 1.0);
	}

	gl_FragColor = vec4(texture2D(u_TextureMap, uv + offset).rgb, 1.0);
}
