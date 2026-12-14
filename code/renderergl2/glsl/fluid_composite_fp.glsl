// Liquid gore (tr_fluid.c): shades the smoothed blood surface over the scene
// at full resolution.  Normals come from the smoothed depth; the scene
// behind is seen through the blood, bent a little and absorbed by its
// thickness (Beer-Lambert: thin edges a clear light red, thick parts
// dark); the light grid and the dynamic lights light the body of it and
// give it sharp highlights; a fresnel reflection of the cube map
// (HIGH_QUALITY: of the screen first) lies over it.  Premultiplied out.
//
// DEPTH_ONLY writes the blood's depth where it is mostly opaque instead.

uniform sampler2D u_Fluid;   // smoothed: depth, thickness, darkness * thickness, coverage

out vec4 out_Color;

// bilinear read of the reduced target; the depth only from texels with blood
vec4 FluidAt(vec2 uv)
{
	vec2 ps = u_SmallRect.xy + uv * u_SmallRect.zw - 0.5;
	vec2 f = fract(ps);
	ivec2 b = ivec2(floor(ps));
	vec4 s00 = texelFetch(u_Fluid, b, 0);
	vec4 s10 = texelFetch(u_Fluid, b + ivec2(1, 0), 0);
	vec4 s01 = texelFetch(u_Fluid, b + ivec2(0, 1), 0);
	vec4 s11 = texelFetch(u_Fluid, b + ivec2(1, 1), 0);
	vec4 w = vec4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
	vec3 rest = s00.yzw * w.x + s10.yzw * w.y + s01.yzw * w.z + s11.yzw * w.w;
	vec4 v = vec4(s00.x > 0.0 ? w.x : 0.0, s10.x > 0.0 ? w.y : 0.0, s01.x > 0.0 ? w.z : 0.0, s11.x > 0.0 ? w.w : 0.0);
	float sw = v.x + v.y + v.z + v.w;
	float z = sw > 0.0 ? (s00.x * v.x + s10.x * v.y + s01.x * v.z + s11.x * v.w) / sw : 0.0;
	return vec4(z, rest);
}

float FluidZ(vec2 uv, float fallback)
{
	float z = FluidAt(uv).x;
	return z > 0.0 ? z : fallback;
}

void main()
{
	vec2 uv = (gl_FragCoord.xy - u_Rect.xy) / u_Rect.zw;
	vec4 F = FluidAt(uv);
	float alpha = smoothstep(0.28, 0.5, F.w);
	if (F.x <= 0.0 || alpha < 0.004)
		discard;

	float z = F.x;

#ifdef DEPTH_ONLY
	if (alpha < 0.5)
		discard;
	gl_FragDepth = WindowDepth(z);
	out_Color = vec4(0.0);
#else
	vec3 ray = ViewRay(uv);
	vec3 P = u_ViewOrigin + ray * z;

	// normal: the smaller of the two differences on each axis, so the
	// silhouette against what is behind does not bend it
	vec2 px = vec2(1.0 / u_SmallRect.z, 0.0);
	vec2 py = vec2(0.0, 1.0 / u_SmallRect.w);
	float zr = FluidZ(uv + px, z), zl = FluidZ(uv - px, z);
	float zu = FluidZ(uv + py, z), zd = FluidZ(uv - py, z);
	vec3 Pr = u_ViewOrigin + ViewRay(uv + px) * zr;
	vec3 Pl = u_ViewOrigin + ViewRay(uv - px) * zl;
	vec3 Pu = u_ViewOrigin + ViewRay(uv + py) * zu;
	vec3 Pd = u_ViewOrigin + ViewRay(uv - py) * zd;
	vec3 dx = abs(zr - z) < abs(z - zl) ? Pr - P : P - Pl;
	vec3 dy = abs(zu - z) < abs(z - zd) ? Pu - P : P - Pd;
	vec3 V = -normalize(ray);
	vec3 N = cross(dx, dy);
	N = dot(N, N) > 1e-12 ? normalize(N) : V;
	if (dot(N, V) < 0.0)
		N = -N;
	// a faint ripple, so big flat sheets are not glass
	N = normalize(N + 0.035 * vec3(Noise3(P * 0.9 + u_ViewInfo.z * 0.7), Noise3(P * 0.9 + 13.0), Noise3(P * 0.9 + 29.0)));

	// blood is never clear: even a flattened drop is a film of it
	float thick = F.y + 0.7;
	float dark = clamp(F.z / max(F.y, 0.001), 0.0, 1.0);
	float NdotV = max(dot(N, V), 0.0);
	float fres = 0.025 + 0.975 * pow(1.0 - NdotV, 5.0);

	vec3 ambient, directed, L;
	GridLight(P, ambient, directed, L);
	float rough = 0.13;
	float NdotL = dot(N, L);
	vec3 diffuse = ambient + directed * max((NdotL + 0.4) / 1.4, 0.0);
	vec3 spec = directed * SpecLobe(N, L, V, rough) * max(NdotL, 0.0);
	Dlights(P, N, V, rough, 0.4, diffuse, spec);
	spec *= 0.35;

	// the scene behind, bent by the surface and absorbed on the way
	// blood is nearly opaque: only thin edges let a deep red through
	vec3 sigma = mix(vec3(0.32, 3.2, 3.6), vec3(0.8, 5.0, 5.5), dark);
	vec3 T = exp(-sigma * thick);
	vec2 bend = vec2(dot(N, u_ViewRight), dot(N, u_ViewUp)) * 0.018 * clamp(thick * 0.3, 0.0, 1.0) * clamp(200.0 / z, 0.3, 2.0);
	vec3 behind = texture(u_SceneColor, FullTex(clamp(uv - bend, vec2(0.0), vec2(1.0)))).rgb;
	vec3 albedo = vec3(0.24, 0.013, 0.011) * (1.0 - 0.5 * dark);
	vec3 body = albedo * diffuse;
	vec3 through = behind * T + body * (1.0 - T);

	vec3 R = reflect(-V, N);
	vec3 env = Environment(R, rough, ambient, directed);
#ifdef HIGH_QUALITY
	vec4 ssr = ScreenReflect(P + N * 0.5, R);
	env = mix(env, ssr.rgb, ssr.a);
#endif

	// the silhouette's normals are guesses: no fresnel rim, no glints there
	float inner = smoothstep(0.35, 0.9, F.w);
	fres = min(fres, 0.3) * inner;
	vec3 color = through * (1.0 - fres) + env * fres + spec * inner;
	out_Color = vec4(color * alpha, alpha);
#endif
}
