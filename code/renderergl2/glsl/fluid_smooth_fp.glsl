// Liquid gore (tr_fluid.c): one direction of the separable smoothing of the
// splatted drops, at the drop resolution.  The depth gets a bilateral
// filter (taps far behind or in front count less), which turns the noisy
// ellipsoids into one smooth liquid surface; where a pixel has no drop but
// most of its neighbours do, it is filled, so drops close together melt
// into one.  Thickness, darkness and coverage get a plain gaussian.
//
// Out: x view depth (0: nothing), y thickness, z darkness * thickness,
// w coverage.  FIRST_PASS reads the splat targets, later passes the last
// output.  MIST_COMPOSITE is the upsampling of the mist target instead.

uniform sampler2D u_Fluid;
uniform sampler2D u_Thick;
uniform sampler2D u_Mist;
uniform vec4 u_Dir;      // xy: direction in texels, z: filter size in world units, w: depth range
uniform vec4 u_Params;   // x: most taps each side
uniform vec4 u_Clamp;    // texels that hold this frame's data: min xy, max xy

out vec4 out_Color;

#ifdef MIST_COMPOSITE
void main()
{
	vec2 uv = (gl_FragCoord.xy - u_Rect.xy) / u_Rect.zw;
	vec4 m = texture(u_Mist, (u_SmallRect.xy + uv * u_SmallRect.zw) * u_TexSize.zw);
	if (m.a < 0.002)
		discard;
	out_Color = m;
}
#else
vec4 Tap(ivec2 p)
{
	p = clamp(p, ivec2(u_Clamp.xy), ivec2(u_Clamp.zw));
#ifdef FIRST_PASS
	vec4 t = texelFetch(u_Thick, p, 0);
	return vec4(texelFetch(u_Fluid, p, 0).r, t.x, t.y, min(t.w, 1.5));
#else
	return texelFetch(u_Fluid, p, 0);
#endif
}

void main()
{
	ivec2 p = ivec2(gl_FragCoord.xy);
	ivec2 dir = ivec2(u_Dir.xy);
	vec4 c = Tap(p);
	float zc = c.x;
	int taps = int(u_Params.x);

	// pixels per world unit at this depth
	float pixPerUnit = u_SmallRect.w * 0.5 / u_Tan.y;
	float sigma = zc > 0.0 ? clamp(u_Dir.z * pixPerUnit / zc, 0.75, float(taps) * 0.5) : float(taps) * 0.4;
	float inv2s2 = 0.5 / (sigma * sigma);
	int n = min(taps, int(ceil(sigma * 2.5)));

	vec3 acc = vec3(0.0);
	float wAll = 0.0, wValid = 0.0, zSum = 0.0, zW = 0.0;
	for (int i = -n; i <= n; i++)
	{
		vec4 s = (i == 0) ? c : Tap(p + dir * i);
		float ws = exp(-float(i * i) * inv2s2);
		acc += s.yzw * ws;
		wAll += ws;
		if (s.x > 0.0)
		{
			float wr = 1.0;
			if (zc > 0.0)
			{
				float dz = (s.x - zc) / u_Dir.w;
				wr = exp(-dz * dz);
			}
			zSum += s.x * ws * wr;
			zW += ws * wr;
			wValid += ws;
		}
	}

	float z = 0.0;
	if (zW > 0.0 && (zc > 0.0 || wValid > 0.42 * wAll))
		z = zSum / zW;
	out_Color = vec4(z, acc / wAll);
}
#endif
