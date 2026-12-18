// Screen space contact shadows (r_contactShadows, tr_contactshadow.c): a
// short ray march toward the main light through the prepass depth, after the
// depth prepass and before the main pass.
//
// PASS_MARCH  at half resolution (r_contactShadowResolution 2: one full
//             resolution pixel of each 2x2, which one turns every frame with
//             r_taa) or full; per pixel: the view space position and a normal rebuilt from
//             the depth; a few steps toward the light, each projected back to
//             the screen and tested against the depth there.  A step that is
//             behind what the screen shows, by less than the thickness an
//             object is assumed to have, is in shadow.  Hits far along the
//             ray count less (a soft tail, the penumbra), and so do steps far
//             behind the surface they hit (no halo round a player standing in
//             front of a distant wall).  The world casts only on models: its
//             shadows on itself are in the light map already, and a second
//             one would darken it twice.  Models cast on everything.  A
//             pixel is a model where the full depth is in front of the
//             depth of the world alone.  Out: r occlusion 0..1, g view distance.
// PASS_BLUR   to full resolution: a 3x3 filter over the march, each sample
//             weighted by how well its distance matches the pixel's, so a
//             shadow never bleeds across a silhouette; it also averages the
//             step jitter.
//             Out: the visibility the main pass multiplies the direct light
//             by, with the strength already in it (1 = lit).
// PASS_SHOW   r_contactShadowDebug 1: the visibility on screen.
//
// Only the depth buffer is read: a caster the viewer cannot see is not in it,
// so nothing hidden can throw a shadow (cg_occludedFx).

uniform sampler2D u_Depth;     // the prepass depth, full resolution
uniform sampler2D u_WorldDepth; // the prepass depth of the world alone (no models)
uniform sampler2D u_Input;     // PASS_BLUR / PASS_SHOW: the pass before

uniform vec4 u_Proj;           // x: tan(fovX / 2), y: tan(fovY / 2), z: zFar / zNear, w: zFar
uniform vec4 u_TexSize;        // xy: size of the target, zw: 1 / size
uniform vec4 u_Light;          // xyz: toward the light, view space (x right, y up, z forward); w: strength 0..1
uniform vec4 u_Params;         // x: ray length (world units), y: steps, z: thickness, w: jitter shift of this frame
uniform vec4 u_Params2;        // x: fade start distance, y: fade end distance, z: shortest ray on screen (pixels)
uniform vec4 u_Params3;        // x: march scale (1 full, 2 half), yz: the full resolution pixel of each 2x2 the march takes; w: unused

in vec2 var_TexCoords;
out vec4 out_Color;

#define MAX_STEPS 32

float Linear(float d)
{
	return u_Proj.w / mix(u_Proj.z, 1.0, d);
}

vec3 ViewPosition(vec2 s, float z)
{
	return vec3((s * 2.0 - 1.0) * u_Proj.xy * z, z);
}

float DepthAt(ivec2 p)
{
	p = clamp(p, ivec2(0), ivec2(u_TexSize.xy) - 1);
	return Linear(texelFetch(u_Depth, p, 0).r);
}

// whether a model, not the world, is what the screen shows here, at view
// distance z
bool ModelAt(ivec2 p, float z)
{
	p = clamp(p, ivec2(0), ivec2(u_TexSize.xy) - 1);
	float w = texelFetch(u_WorldDepth, p, 0).r;
	return w >= 1.0 || Linear(w) > z + 0.5 + z * 0.002;
}

// Jimenez 2014: even, cheap, and a 3x3 filter averages it out
float InterleavedGradientNoise(vec2 p)
{
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

#if defined(PASS_MARCH)
void main()
{
	ivec2 pix = min(ivec2(gl_FragCoord.xy) * int(u_Params3.x) + ivec2(u_Params3.yz), ivec2(u_TexSize.xy) - 1);
	float d = texelFetch(u_Depth, pix, 0).r;

	if (d >= 1.0)
	{
		out_Color = vec4(0.0, 65000.0, 0.0, 0.0);
		return;
	}

	float z = Linear(d);
	vec2 texel = u_TexSize.zw;
	vec2 uv = (vec2(pix) + 0.5) * texel;
	vec3 P = ViewPosition(uv, z);
	vec3 L = u_Light.xyz;

	// normal from the depth: on each axis the neighbour on the same surface
	float zl = DepthAt(pix + ivec2(-1, 0));
	float zr = DepthAt(pix + ivec2( 1, 0));
	float zd = DepthAt(pix + ivec2( 0,-1));
	float zu = DepthAt(pix + ivec2( 0, 1));
	vec3 dx = abs(zr - z) < abs(z - zl) ? ViewPosition(uv + vec2(texel.x, 0.0), zr) - P : P - ViewPosition(uv - vec2(texel.x, 0.0), zl);
	vec3 dy = abs(zu - z) < abs(z - zd) ? ViewPosition(uv + vec2(0.0, texel.y), zu) - P : P - ViewPosition(uv - vec2(0.0, texel.y), zd);
	vec3 N = normalize(cross(dy, dx));
	if (dot(N, P) > 0.0)
		N = -N;

	// a face turned from the light gets none of it: its light is someone
	// else's, the shadow would only darken it twice
	float facing = smoothstep(0.02, 0.2, dot(N, L));

	// fade with distance, and where the whole ray is too short on screen to
	// find anything but the surface it starts on
	float len = u_Params.x;
	vec3 E = P + L * len;
	float fade = 1.0 - smoothstep(u_Params2.x, u_Params2.y, z);
	if (E.z > 1.0)
	{
		vec2 a = P.xy / (P.z * u_Proj.xy);
		vec2 b = E.xy / (E.z * u_Proj.xy);
		float pixels = length((b - a) * 0.5 * u_TexSize.xy);
		fade *= smoothstep(u_Params2.z, 2.0 * u_Params2.z, pixels);
	}

	// a model takes shadows from everything, the world only from models
	bool receiverModel = ModelAt(pix, z);

	float occ = 0.0;
	if (facing * fade > 0.0)
	{
		int steps = int(u_Params.y);
		float stepLen = len / u_Params.y;
		float jitter = fract(InterleavedGradientNoise(vec2(pix)) + u_Params.w);
		// off the surface along its normal, against acne from depth precision
		vec3 start = P + N * (0.4 + z * 0.0015);
		float thick = u_Params.z;

		for (int i = 0; i < MAX_STEPS; i++)
		{
			if (i >= steps)
				break;
			float t = (float(i) + jitter) * stepLen;
			vec3 Q = start + L * t;
			if (Q.z < 1.0)
				break;
			vec2 q = Q.xy / (Q.z * u_Proj.xy) * 0.5 + 0.5;
			if (q.x < 0.0 || q.y < 0.0 || q.x > 1.0 || q.y > 1.0)
				break;
			float zs = DepthAt(ivec2(q * u_TexSize.xy));
			float delta = Q.z - zs;
			float bias = 0.25 + Q.z * 0.002;
			if (delta > bias && (receiverModel || ModelAt(ivec2(q * u_TexSize.xy), zs)))
			{
				// thicker far away, where the depth is coarse
				float th = thick * (1.0 + Q.z * 0.001);
				float w = 1.0 - smoothstep(0.5 * th, th, delta);
				// the tail of the ray: a soft end instead of a hard line
				w *= 1.0 - smoothstep(0.35, 1.0, t / len);
				occ = max(occ, w);
				if (occ > 0.99)
					break;
			}
		}
	}

	out_Color = vec4(occ * facing * fade, z, 0.0, 0.0);
}
#endif

#if defined(PASS_BLUR)
void main()
{
	ivec2 pix = ivec2(gl_FragCoord.xy);
	float z = DepthAt(pix);
	float scale = u_Params3.x;
	ivec2 size = textureSize(u_Input, 0);
	// where this pixel falls in the march, in its pixels
	vec2 h = (vec2(pix) - u_Params3.yz) / scale;
	ivec2 c = ivec2(floor(h + 0.5));
	// a tenth of a unit per hundred units of distance: neighbours on the
	// same surface, not the wall behind a player's leg
	float tol = 1.0 / (0.5 + z * 0.02);
	float sum = 0.0, wsum = 0.0;

	// full resolution: 3x3 around the pixel; half: the 2x2 of the march
	// around it, which a 2x2 jitter already spreads over 4x4 pixels
	int lo = scale > 1.5 ? 0 : -1;
	if (scale > 1.5)
		c = ivec2(floor(h));

	for (int y = lo; y <= 1; y++)
	{
		for (int x = lo; x <= 1; x++)
		{
			ivec2 p = c + ivec2(x, y);
			if (p.x < 0 || p.y < 0 || p.x >= size.x || p.y >= size.y)
				continue;
			vec2 s = texelFetch(u_Input, p, 0).rg;
			vec2 o = vec2(p) - h;
			// bilinear over the 2x2 of the march, a soft tent over 3x3 at full resolution
			vec2 t = max(vec2(1.0) - abs(o) / (scale > 1.5 ? 1.0 : 1.6), vec2(0.0));
			float w = exp2(-abs(s.g - z) * tol) * t.x * t.y + 1e-4;
			sum += s.r * w;
			wsum += w;
		}
	}

	out_Color = vec4(1.0 - u_Light.w * (sum / max(wsum, 1e-4)), 0.0, 0.0, 1.0);
}
#endif

#if defined(PASS_SHOW)
void main()
{
	float v = texelFetch(u_Input, ivec2(gl_FragCoord.xy), 0).r;
	out_Color = vec4(vec3(v), 1.0);
}
#endif
