// Glow of the dynamic lights in the air (FX-35).
//
// PASS_SCATTER, at half resolution: for each light, the light the air along
// this pixel's view ray scatters towards the eye, from the eye to the scene
// depth.  The light falls off like the renderer's dynamic lights, as 1 / d^2
// less its value at the radius r (so it ends there), softened by a small
// core c so it stays finite at the centre:
//
//     f(d) = r^2 * (1 / (d^2 + c^2) - 1 / (r^2 + c^2))
//
// Along the ray, d^2 = h^2 + t^2 with h the ray's closest distance to the
// light and t the offset from that closest point, so with H^2 = h^2 + c^2
// the integral over the part [a, b] inside the sphere and in front of the
// surface is closed form:
//
//     r^2 * ((atan(b / H) - atan(a / H)) / H - (b - a) / (r^2 + c^2))
//
// and the difference of the two arc tangents is one atan2, the angle the
// segment subtends.  Thin, even air, single scattering, no extinction (the
// distance haze drawn later covers far glow as it covers everything).
//
// Output: rgb the glow, a the linear depth it was worked out for (one of
// the four full resolution depths under the pixel: the nearest or the
// farthest, in a checkerboard, so the upsample finds both near silhouettes).
//
// DLIGHT_SHADOWS: a light with a shadow map (u_DlightShadow.x >= 0) is
// integrated by a short march instead, with equi-angular samples (dense
// where the light is close to the ray, the same 1 / d^2 law) and a lookup
// in its cube of FX-34's atlas at each one (DlightShadowPoint, which calls
// FX-34's DlightShadow from dshadow_common.glsl, prepended under
// USE_DSHADOW): its shafts.  Lit everywhere, it gives the closed form back.
//
// PASS_COMPOSITE, at full resolution: a joint bilateral upsample (the four
// nearest half resolution pixels, weighted by how close their depth is to
// this pixel's) and the glow out, to be added (HDR) or screened (8 bit).

in vec2 var_TexCoords;
out vec4 out_Color;

uniform sampler2D u_ScreenDepthMap;
uniform vec4 u_ViewInfo;     // x: zFar/zNear, y: zFar, z: frame number
uniform vec4 u_FullRect;     // the viewport, full resolution pixels: xy origin, zw size
uniform vec4 u_SmallRect;    // the same in the half resolution target

#define SKY_DEPTH 0.99999

float LinearDepth(float d)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, d);
}

#if defined(PASS_SCATTER)

flat in vec4 var_Vis0;
flat in vec4 var_Vis1;

uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;  // unit
uniform vec3 u_ViewRight;    // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;       // scaled by tan(fovY / 2)
uniform vec4 u_Counts;       // x: lights

uniform vec4 u_DlightPos[MAX_LIGHTS];    // xyz origin, w: radius^2
uniform vec4 u_DlightColor[MAX_LIGHTS];  // rgb: colour * density * radius^2 * fades, w: core^2

#if defined(DLIGHT_SHADOWS)
// FX-34's u_DShadowInfo0 of each light: x its row in the atlas (< 0: the
// closed form), y its drawn faces (0: lit everywhere), zw its depth range
uniform vec4 u_DlightShadow[MAX_LIGHTS];

#define SHADOW_STEPS 16

// How much of light l reaches the point of air p: 1 lit, 0 in shadow.
float DlightShadowPoint(int l, vec3 p)
{
#if defined(USE_DSHADOW)
	// FX-34's lookup reads its light from u_DShadowInfo0, a plain global in
	// this pass (tr_dlightvol.c); a point of air has no normal to offset
	// along, and faces the light
	u_DShadowInfo0 = u_DlightShadow[l];
	return DlightShadow(p - u_DlightPos[l].xyz, vec3(0.0), 1.0);
#else
	return 1.0;
#endif
}

// The integral of f(d) * DlightShadow along [a, b] (offsets from the closest
// point), equi-angular: the angle seen from the light is even in its samples,
// so f / pdf is smooth and a few samples do.
float MarchShadowed(int l, vec3 o, vec3 dir, float t0, float a, float b, float H, float k, float jitter)
{
	float ta = atan(a, H);
	float tb = atan(b, H);
	float sum = 0.0;

	for (int i = 0; i < SHADOW_STEPS; i++)
	{
		float th = mix(ta, tb, (float(i) + jitter) * (1.0 / float(SHADOW_STEPS)));
		float t = H * tan(th);
		// f / pdf, less the common r^2 (tb - ta) / H
		float g = 1.0 - k * (H * H + t * t);
		sum += max(g, 0.0) * DlightShadowPoint(l, o + dir * (t0 + t));
	}
	return sum * (tb - ta) / (H * float(SHADOW_STEPS));
}
#endif

void main()
{
	// the four full resolution pixels under this one
	ivec2 hp = ivec2(gl_FragCoord.xy) - ivec2(u_SmallRect.xy);
	ivec2 lo = ivec2(u_FullRect.xy);
	ivec2 hi = lo + ivec2(u_FullRect.zw) - 1;
	ivec2 base = lo + hp * 2;
	float d0 = texelFetch(u_ScreenDepthMap, min(base, hi), 0).r;
	float d1 = texelFetch(u_ScreenDepthMap, min(base + ivec2(1, 0), hi), 0).r;
	float d2 = texelFetch(u_ScreenDepthMap, min(base + ivec2(0, 1), hi), 0).r;
	float d3 = texelFetch(u_ScreenDepthMap, min(base + ivec2(1, 1), hi), 0).r;
	float depth = ((hp.x + hp.y) & 1) != 0 ? max(max(d0, d1), max(d2, d3)) : min(min(d0, d1), min(d2, d3));
	float z = LinearDepth(depth);

	// the view ray through the middle of the four
	vec2 uv = (vec2(hp * 2) + 1.0) / u_FullRect.zw;
	vec3 ray = u_ViewForward + (uv.x * 2.0 - 1.0) * u_ViewRight + (uv.y * 2.0 - 1.0) * u_ViewUp;
	float len = length(ray);
	vec3 dir = ray / len;
	// how far along it the surface is; past the sky, as far as any light reaches
	float ts = depth >= SKY_DEPTH ? 1.0e7 : z * len;

	float vis[8] = float[8](var_Vis0.x, var_Vis0.y, var_Vis0.z, var_Vis0.w, var_Vis1.x, var_Vis1.y, var_Vis1.z, var_Vis1.w);
	int n = int(u_Counts.x);
	vec3 sum = vec3(0.0);

#if defined(DLIGHT_SHADOWS)
	// interleaved gradient noise, moving each frame, for the march
	vec2 fc = gl_FragCoord.xy + 5.588238 * mod(u_ViewInfo.z, 64.0);
	float jitter = fract(52.9829189 * fract(dot(fc, vec2(0.06711056, 0.00583715))));
#endif

	for (int l = 0; l < MAX_LIGHTS; l++)
	{
		if (l >= n)
			break;
		if (vis[l] <= 0.0)
			continue;

		vec4 lp = u_DlightPos[l];
		vec4 lc = u_DlightColor[l];
		vec3 v = lp.xyz - u_ViewOrigin;
		float t0 = dot(v, dir);
		float h2 = max(dot(v, v) - t0 * t0, 0.0);
		float c2 = lp.w - h2;
		if (c2 <= 0.0)
			continue;   // the ray misses the light's sphere

		// the part inside the sphere, between the eye and the surface
		float c = sqrt(c2);
		float a = max(-c, -t0);
		float b = min(c, ts - t0);
		if (b <= a)
			continue;

		float H2 = h2 + lc.w;
		float H = sqrt(H2);
		float k = 1.0 / (lp.w + lc.w);
		float I;
#if defined(DLIGHT_SHADOWS)
		if (u_DlightShadow[l].x >= 0.0)
			I = MarchShadowed(l, u_ViewOrigin, dir, t0, a, b, H, k, jitter);
		else
#endif
			I = atan(H * (b - a), H2 + a * b) / H - (b - a) * k;

		sum += lc.rgb * (vis[l] * max(I, 0.0));
	}

	out_Color = vec4(sum, z);
}

#elif defined(PASS_COMPOSITE)

uniform sampler2D u_ScatterMap;
uniform vec4 u_Blend;        // x: 1 screened into an 8 bit target, 0 added; y: 1 the glow alone (r_dlightVolumetricDebug 1)

void main()
{
	ivec2 fp = ivec2(gl_FragCoord.xy);
	float z = LinearDepth(texelFetch(u_ScreenDepthMap, fp, 0).r);

	// this pixel in the half resolution target, and its four nearest pixels
	vec2 sp = (vec2(fp) - u_FullRect.xy + 0.5) * 0.5 - 0.5;
	vec2 base = floor(sp);
	vec2 f = sp - base;
	ivec2 lo = ivec2(u_SmallRect.xy);
	ivec2 hi = lo + ivec2(u_SmallRect.zw) - 1;
	ivec2 s0 = lo + ivec2(base);

	vec3 sum = vec3(0.0);
	float wsum = 0.0;
	for (int i = 0; i < 4; i++)
	{
		ivec2 o = ivec2(i & 1, i >> 1);
		vec4 s = texelFetch(u_ScatterMap, clamp(s0 + o, lo, hi), 0);
		vec2 bw = mix(1.0 - f, f, vec2(o));
		// a few percent of the depth apart counts as the same surface
		float r = abs(s.a - z) / max(0.03 * z, 1.0);
		float w = bw.x * bw.y / (1.0 + r * r) + 1.0e-5;
		sum += s.rgb * w;
		wsum += w;
	}
	vec3 glow = sum / wsum;

	if (u_Blend.y > 0.5)
		out_Color = vec4(glow, 1.0);
	else
		out_Color = vec4(u_Blend.x > 0.5 ? min(glow, vec3(1.0)) : glow, 0.0);
}

#endif
