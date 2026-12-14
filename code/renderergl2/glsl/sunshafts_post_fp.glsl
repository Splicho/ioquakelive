// Sun shafts, the passes after the march.  One file, one pass per define:
//
// PASS_TEMPORAL   reprojects last frame's result onto this frame and blends
//                 it with the new, jittered march; clamped to the new
//                 neighbourhood so moving occluders do not leave trails.
// PASS_BLUR       a wide separable blur that does not cross depth edges.
// PASS_COMPOSITE  full resolution: depth aware upsample, sun colour and
//                 phase.  Written as  scene * a + light:  a is the haze's
//                 transmittance to the surface, from the march (the light
//                 it scatters away is what dims shaded air behind the
//                 beams), times 1 - light in an 8 bit target, a screen
//                 blend that never passes white.
//
// PASS_DUST       motes of dust that glint where the sun reaches them; the
//                 vertex shader (sunshafts_vp) places and lights them.
//
// The reduced resolution targets hold r = shaft, g = linear depth / zFar,
// b = dynamic light, a = transmittance (not filtered over time or space:
// it has no jitter to hide).

in vec2 var_TexCoords;
out vec4 out_Color;

uniform sampler2D u_Current;
uniform vec4 u_EffectRect;    // viewport inside the small targets: xy origin, zw size, in texels
uniform vec4 u_ViewInfo;      // x: zFar/zNear, y: zFar

ivec2 smallTexel(vec2 uv)
{
	return ivec2(u_EffectRect.xy + min(uv * u_EffectRect.zw, u_EffectRect.zw - 1.0));
}

vec4 fetchClamped(sampler2D tex, ivec2 p)
{
	ivec2 lo = ivec2(u_EffectRect.xy);
	ivec2 hi = lo + ivec2(u_EffectRect.zw) - 1;
	return texelFetch(tex, clamp(p, lo, hi), 0);
}

// how alike two normalised depths are; sky and near walls never mix
float depthWeight(float a, float b)
{
	return exp(-abs(a - b) / (0.04 * min(a, b) + 0.0015));
}

#if defined(PASS_TEMPORAL)

uniform sampler2D u_History;
uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;
uniform vec3 u_ViewRight;     // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;        // scaled by tan(fovY / 2)
uniform vec3 u_PrevOrigin;
uniform vec3 u_PrevForward;
uniform vec3 u_PrevRight;     // unit
uniform vec3 u_PrevUp;        // unit
uniform vec4 u_Blend;         // x: history weight, 0 drops it, yz: previous tan(fov / 2), w: max distance

void main()
{
	ivec2 p = smallTexel(var_TexCoords);
	vec4 cur = fetchClamped(u_Current, p);

	vec2 lo = cur.rb, hi = cur.rb;
	for (int y = -1; y <= 1; y++)
	for (int x = -1; x <= 1; x++)
	{
		vec2 s = fetchClamped(u_Current, p + ivec2(x, y)).rb;
		lo = min(lo, s);
		hi = max(hi, s);
	}

	// where this pixel's air was on screen last frame: use a point at
	// the surface, or as far as the march goes
	vec2 uv = var_TexCoords;
	vec3 dir = u_ViewForward + (uv.x * 2.0 - 1.0) * u_ViewRight + (uv.y * 2.0 - 1.0) * u_ViewUp;
	float z = min(cur.g * u_ViewInfo.y, u_Blend.w / length(dir));
	vec3 rel = u_ViewOrigin + dir * z - u_PrevOrigin;

	float pz = dot(rel, u_PrevForward);
	float w = u_Blend.x;
	vec2 prev = vec2(0.0);
	if (pz > 1.0)
		prev = 0.5 + 0.5 * vec2(dot(rel, u_PrevRight) / (pz * u_Blend.y), dot(rel, u_PrevUp) / (pz * u_Blend.z));
	if (pz <= 1.0 || any(lessThan(prev, vec2(0.0))) || any(greaterThan(prev, vec2(1.0))))
		w = 0.0;

	vec2 hist = texture(u_History, (u_EffectRect.xy + prev * u_EffectRect.zw) / vec2(textureSize(u_History, 0))).rb;
	hist = clamp(hist, lo, hi);

	vec2 res = mix(cur.rb, hist, w);
	out_Color = vec4(res.x, cur.g, res.y, cur.a);
}

#elif defined(PASS_BLUR)

uniform vec4 u_Dir;           // xy: texel step

void main()
{
	ivec2 p = smallTexel(var_TexCoords);
	vec4 c = fetchClamped(u_Current, p);

	// 9 taps u_Dir apart, a gaussian about 2.7 taps wide
	const float weights[5] = float[5](1.0, 0.932, 0.755, 0.531, 0.325);
	vec2 sum = c.rb;
	float wsum = 1.0;
	for (int i = 1; i < 5; i++)
	{
		ivec2 off = ivec2(round(u_Dir.xy * float(i)));
		vec4 a = fetchClamped(u_Current, p + off);
		vec4 b = fetchClamped(u_Current, p - off);
		float wa = weights[i] * depthWeight(c.g, a.g);
		float wb = weights[i] * depthWeight(c.g, b.g);
		sum += a.rb * wa + b.rb * wb;
		wsum += wa + wb;
	}

	sum /= wsum;
	out_Color = vec4(sum.x, c.g, sum.y, c.a);
}

#elif defined(PASS_COMPOSITE)

uniform sampler2D u_ScreenDepthMap;
uniform vec4 u_DepthRect;     // viewport inside the depth texture: xy origin, zw size, in uv
uniform vec3 u_ViewForward;
uniform vec3 u_ViewRight;     // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;        // scaled by tan(fovY / 2)
uniform vec3 u_SunDir;
uniform vec4 u_Color;         // rgb: sun colour times strength, a: 1 to apply the phase function
uniform vec3 u_DlightColor;   // colour of the dynamic lights' glow
uniform vec4 u_Blend;         // x: soft limit of the added light, y: 1 for a screen blend, z: debug view

// Henyey-Greenstein, normalised so isotropic is 1
float phaseHG(float c, float g)
{
	float g2 = g * g;
	return (1.0 - g2) / pow(1.0 + g2 - 2.0 * g * c, 1.5);
}

void main()
{
	vec2 uv = var_TexCoords;
	float depth = texture(u_ScreenDepthMap, u_DepthRect.xy + uv * u_DepthRect.zw).r;
	float z = depth >= 0.99999 ? 1.0 : min(u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth), u_ViewInfo.y) / u_ViewInfo.y;

	// joint bilateral upsample from the four nearest small texels
	vec2 sp = u_EffectRect.xy + uv * u_EffectRect.zw - 0.5;
	ivec2 i0 = ivec2(floor(sp));
	vec2 f = sp - floor(sp);
	vec4 s00 = fetchClamped(u_Current, i0);
	vec4 s10 = fetchClamped(u_Current, i0 + ivec2(1, 0));
	vec4 s01 = fetchClamped(u_Current, i0 + ivec2(0, 1));
	vec4 s11 = fetchClamped(u_Current, i0 + ivec2(1, 1));
	vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y) + 1e-3;
	w *= vec4(depthWeight(z, s00.g), depthWeight(z, s10.g), depthWeight(z, s01.g), depthWeight(z, s11.g)) + 1e-4;
	w /= dot(w, vec4(1.0));
	float shaft = dot(w, vec4(s00.r, s10.r, s01.r, s11.r));
	float dlight = dot(w, vec4(s00.b, s10.b, s01.b, s11.b));
	float trans = dot(w, vec4(s00.a, s10.a, s01.a, s11.a));

	vec3 ray = u_ViewForward + (uv.x * 2.0 - 1.0) * u_ViewRight + (uv.y * 2.0 - 1.0) * u_ViewUp;
	float phase = 1.0;
	if (u_Color.a > 0.5)
	{
		// mostly forward scattering, as haze and dust do, plus an
		// isotropic part so the beams still read from the side
		phase = mix(1.0, phaseHG(dot(normalize(ray), u_SunDir), 0.45), 0.5);
		// the sky around the sun is already its brightest part
		if (depth >= 0.99999)
			phase = mix(1.0, phase, 0.4);
	}

	vec3 light = u_Color.rgb * (shaft * phase) + u_DlightColor * dlight;
	// a soft knee: thick shafts saturate instead of burning out the image
	light = light / (1.0 + light / u_Blend.x);

	float keep = trans;
	if (u_Blend.y > 0.5)
		keep *= 1.0 - clamp(dot(light, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);

	if (u_Blend.z > 0.5)
		light = vec3(shaft * 4.0) + u_DlightColor * dlight;

	out_Color = vec4(light, keep);
}

#elif defined(PASS_DUST)

in vec3 var_Color;

void main()
{
	vec2 c = gl_PointCoord * 2.0 - 1.0;
	float a = max(1.0 - dot(c, c), 0.0);
	out_Color = vec4(var_Color * (a * a), 0.0);
}

#endif
