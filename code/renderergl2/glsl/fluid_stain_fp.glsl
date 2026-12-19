// Liquid gore (tr_fluid.c): shades the stain layer (the summed thickness of
// all blood stains on screen, fluid_wet_fp) over the scene, once per pixel.
//
// The floor is seen through the blood: absorbed by its thickness, so thin
// rims are a translucent dark red that shows the stone and thick parts go
// to deep maroon and near black; drying turns it darker, browner and duller.  The
// blood's own colour is lit by the light grid and the dynamic lights at
// the pixel, so in a dark room it is dark.  The thickness is also a height
// over the surface: its slope bends the normal (a meniscus at the edge, a
// low dome in the middle).  Thin blood follows the floor: its own relief is
// guessed from the lit floor (dark grooves and joints low, bright tops
// high), the blood gathers in the low parts and the floor's bumps show in
// its normal; thick blood levels them out.  The wet sheen is a fresnel reflection (cube
// map, screen) and soft highlights, only where it is still wet and thick
// enough, never on the thin rim.  Premultiplied out.
//
// FX-27: a dry stain is its colour alone: the relief, the lights and the
// reflections are worked out only where the gloss shows. FLUID_MATTE (the
// stains of cg_goreQuality 0) multiplies the scene instead.

uniform sampler2D u_Thick;   // the stain layer, full resolution
uniform vec4 u_Clamp;        // pixels drawn this frame: min xy, max xy
uniform vec4 u_Params;       // x: the gloss below which a stain is matte (r_fluidSkip 8: 0)

out vec4 out_Color;

vec3 SurfacePoint(vec2 uv)
{
	return u_ViewOrigin + ViewRay(uv) * SceneZ(uv);
}

float ThickAt(ivec2 p)
{
	return texelFetch(u_Thick, clamp(p, ivec2(u_Clamp.xy), ivec2(u_Clamp.zw)), 0).x;
}

vec3 SceneAt(vec2 uv)
{
	return texture(u_SceneColor, FullTex(uv)).rgb;
}

float Lum(vec3 c)
{
	return dot(c, vec3(0.3, 0.55, 0.15));
}

float Height(float t)
{
	return 1.1 * (1.0 - exp(-t * 1.4));
}

#if defined(WETNESS_DEBUG)
// FX-42, r_wetnessDebug 1: the wetness mask over the scene, cyan how wet,
// red where the blood shades its own sheen
void main()
{
	vec4 S = texelFetch(u_Thick, ivec2(gl_FragCoord.xy), 0);
	float a = max(S.x, S.y) * 0.75;
	if (a < 0.004)
		discard;
	out_Color = vec4(vec3(S.y, S.x, S.x) * a, a);
}
#elif defined(FLUID_MATTE)
// cg_goreQuality 0: the scene times what the blood lets through and what
// it sends back of the light on it (blended over the scene, dst * src), so
// it is lit by the surface like the polygon stains were, but one layer
// however many stains overlap there
void main()
{
	vec4 S = texelFetch(u_Thick, ivec2(gl_FragCoord.xy), 0);
	float t = S.x;
	if (t < 0.004)
		discard;
	float dry = clamp(S.z / t, 0.0, 1.0);
	vec3 sigma = mix(vec3(2.8, 6.0, 6.4), vec3(5.8, 7.2, 7.4), dry);
	vec3 T = exp(-sigma * t);
	vec3 albedo = mix(vec3(0.11, 0.016, 0.012), vec3(0.045, 0.018, 0.014), dry);
	float alpha = smoothstep(0.004, 0.05, t);
	out_Color = vec4(mix(vec3(1.0), T + albedo / 0.3 * (1.0 - T), alpha), 1.0);
}
#else
void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	vec4 S = texelFetch(u_Thick, p, 0);
	float t = S.x;
	if (t < 0.004)
		discard;
	float dry = clamp(S.z / t, 0.0, 1.0);
	// the last few percent of the gloss show nothing: from there on the
	// stain is matte and costs only its colour (a ramp, not a step)
	float wet = clamp((S.y / t - u_Params.x) / (1.0 - u_Params.x), 0.0, 1.0);

	vec2 uv = (gl_FragCoord.xy - u_Rect.xy) / u_Rect.zw;

	// the floor's own relief, from its light: joints and pits are darker
	vec2 fx = vec2(1.0 / u_Rect.z, 0.0), fy = vec2(0.0, 1.0 / u_Rect.w);
	// the scene here and six pixels around: also the floor seen through the
	// blood and the light around it (read once)
	vec3 base = SceneAt(uv);
	vec3 a0 = SceneAt(uv + fx * 6.0), a1 = SceneAt(uv - fx * 6.0), a2 = SceneAt(uv + fy * 6.0), a3 = SceneAt(uv - fy * 6.0);
	float l0 = Lum(base);
	float lAvg = 0.25 * (Lum(a0) + Lum(a1) + Lum(a2) + Lum(a3)) + 0.002;
	float cavity = clamp((l0 - lAvg) / lAvg, -1.0, 1.0);
	// thin blood runs off the high spots into the low ones
	float settle = 1.0 - smoothstep(0.25, 1.1, t);
	t = max(t * (1.0 - 0.45 * cavity * settle), 0.0);
	if (t < 0.004)
		discard;

	// the floor through the blood
	// thin: a dark brownish red over the floor; thick: deep maroon to black;
	// drying darkens it (it absorbs more, the red most), never pales it
	vec3 sigma = mix(vec3(2.8, 6.0, 6.4), vec3(5.8, 7.2, 7.4), dry);
	vec3 T = exp(-sigma * t);
	// the light that reaches this spot: what the surface around it shows,
	// lightmap shadows and dynamic lights included, over a typical albedo
	// (the light grid alone misses the shadows of the lightmap)
	vec3 around = 0.25 * (a0 + a1 + a2 + a3);
	vec3 irradiance = around / 0.3;
	vec3 albedo = mix(vec3(0.11, 0.016, 0.012), vec3(0.045, 0.018, 0.014), dry);
	vec3 color = base * T + albedo * irradiance * (1.0 - T);

	// wet sheen: grazing reflections and soft highlights, not on the rim.
	// Only where it is still wet: the surface, its normal and the lights
	// are worked out for the sheen alone (a dry stain is its colour)
	if (wet > 0.0)
	{
		vec3 ray = ViewRay(uv);
		vec3 P = u_ViewOrigin + ray * SceneZ(uv);
		vec3 V = -normalize(ray);

		// the surface, and the blood on it as a height field, two pixels around
		vec2 ex = vec2(2.0 / u_Rect.z, 0.0), ey = vec2(0.0, 2.0 / u_Rect.w);
		vec3 Pxp = SurfacePoint(uv + ex), Pxm = SurfacePoint(uv - ex);
		vec3 Pyp = SurfacePoint(uv + ey), Pym = SurfacePoint(uv - ey);
		vec3 N0 = cross(Pxp - Pxm, Pyp - Pym);
		N0 = dot(N0, N0) > 1e-10 ? normalize(N0) : V;
		if (dot(N0, V) < 0.0)
			N0 = -N0;
		// the slope from a blurred thickness: steps between stains do not glint
		float txp = 0.25 * (ThickAt(p + ivec2(2, 0)) + ThickAt(p + ivec2(4, 0)) + ThickAt(p + ivec2(3, 2)) + ThickAt(p + ivec2(3, -2)));
		float txm = 0.25 * (ThickAt(p - ivec2(2, 0)) + ThickAt(p - ivec2(4, 0)) + ThickAt(p - ivec2(3, 2)) + ThickAt(p - ivec2(3, -2)));
		float typ = 0.25 * (ThickAt(p + ivec2(0, 2)) + ThickAt(p + ivec2(0, 4)) + ThickAt(p + ivec2(2, 3)) + ThickAt(p + ivec2(-2, 3)));
		float tym = 0.25 * (ThickAt(p - ivec2(0, 2)) + ThickAt(p - ivec2(0, 4)) + ThickAt(p - ivec2(2, 3)) + ThickAt(p - ivec2(-2, 3)));
		// how far inside the stain this pixel is: no sheen on the edge
		float inner = min(min(txp, txm), min(typ, tym));
		float sheen = wet * smoothstep(0.12, 0.5, t) * smoothstep(0.08, 0.35, inner);

		vec3 N = cross((Pxp + N0 * Height(txp)) - (Pxm + N0 * Height(txm)), (Pyp + N0 * Height(typ)) - (Pym + N0 * Height(tym)));
		N = dot(N, N) > 1e-10 ? normalize(N) : N0;
		if (dot(N, N0) < 0.0)
			N = -N;
		// a little liquid wobble in it, and never tipped too far; where thin,
		// the floor's bumps through it
		float lx = Lum(SceneAt(uv + fx)) - Lum(SceneAt(uv - fx)), ly = Lum(SceneAt(uv + fy)) - Lum(SceneAt(uv - fy));
		vec3 tx = normalize(Pxp - Pxm), ty = normalize(Pyp - Pym);
		vec3 bumps = -(tx * lx + ty * ly) / lAvg * 0.08 * settle;
		N = normalize(mix(N0, N, 0.75) + bumps + 0.02 * vec3(Noise3(P * 0.7), Noise3(P * 0.7 + 5.0), 0.0));
		// steep slopes (edges, steps) get none either: they would only glint
		float slope = length(N - N0 * dot(N, N0));
		sheen *= 1.0 - smoothstep(0.08, 0.3, slope);

		if (sheen > 0.0)
		{
			vec3 ambient, directed, L;
			GridLight(P + N0 * 4.0, ambient, directed, L);
			float rough = mix(0.45, 0.14, wet);
			vec3 diffuse = vec3(0.0);
			vec3 spec = directed * SpecLobe(N, L, V, rough) * max(dot(N, L), 0.0);
			Dlights(P + N0, N, V, rough, 0.0, diffuse, spec);

			float NdotV = max(dot(N, V), 0.0);
			float fres = 0.02 + 0.98 * pow(1.0 - NdotV, 5.0);
			vec3 R = reflect(-V, N);
			vec3 env = Environment(R, rough, ambient, directed);
			vec4 ssr = ScreenReflect(P + N0 * 0.5, R);
			env = mix(env, ssr.rgb, ssr.a);
			// highlights only as bright as the spot is lit (no sheen in shadow)
			float litRatio = clamp(dot(around, vec3(0.33)) / max(dot(ambient + directed, vec3(0.33)) * 0.3, 0.002), 0.0, 1.0);
			spec *= litRatio;
			env *= mix(0.25, 1.0, litRatio);
			color += (env * fres + spec * 0.3) * sheen;
		}
	}

	float alpha = smoothstep(0.004, 0.05, t);
	out_Color = vec4(color * alpha, alpha);
}
#endif
