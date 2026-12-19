// Liquid gore (tr_fluid.c): one blood stain, accumulated into the stain
// layer (a deferred decal).  The surface under the pixel comes from the
// depth copy; only points on the stain's plane (within a tolerance) and
// inside its shape (the alpha of the stain's texture) count, so it follows
// grates, edges and corners and never lands on what is in front.
//
// Out (the largest over all stains, max blending): x thickness, y wetness
// * thickness, z dryness * thickness.  Overlapping stains become one pool
// with a single outline; the stain composite (fluid_stain_fp) shades it
// once, so they read as one continuous liquid with no steps where they meet.
// The last texel of the data: thickness and a code, 0 for a stain, 1 + how
// far a run has drained, -(1 + it) for a wall splat draining into its runs,
// 0.5 for a stretch of a blob's trail.
//
// FX-42 (r_wetness), the same projection into the wetness mask instead:
// WETNESS_MASK, a stain: x how wet it leaves the surface (its shape, and a
// damp halo a little past it, times the sixth texel of its row), y how much
// of that is blood thick and wet enough to shade its own sheen
// (fluid_stain_fp).  WATER_PATCH, a wet patch of a water splash: a disc with
// a ragged edge, x its wetness.

uniform sampler2D u_Mask;

flat in vec4 var_Center;   // centre, dryness
flat in vec4 var_U;        // u half extent, uv offset u
flat in vec4 var_V;        // v half extent, uv offset v
flat in vec4 var_Normal;   // normal, wetness
flat in vec4 var_Tex;      // uv scale, thickness, run drain
flat in vec2 var_Len2;     // squared lengths of u and v
#if defined(WETNESS_MASK)
flat in float var_Surf;    // how wet it leaves the surface
#endif

out vec4 out_Color;

#if defined(WATER_PATCH)
void main()
{
	vec2 uv = (gl_FragCoord.xy - u_Rect.xy) / u_Rect.zw;
	vec3 P = u_ViewOrigin + ViewRay(uv) * SceneZ(uv);
	vec3 dp = P - var_Center.xyz;
	float h = dot(dp, var_Normal.xyz);
	if (abs(h) > 3.0)
		discard;
	// a ragged splash: the edge wobbles, a few drops thrown past it
	float r = length(dp - var_Normal.xyz * h) / var_Center.w;
	vec3 q = P * 0.11 + var_Tex.x * 0.37;
	r *= 0.85 + 0.22 * Noise3(q) + 0.08 * Noise3(q * 3.1);
	float m = 1.0 - smoothstep(0.55, 1.0, r);
	float drops = smoothstep(0.55, 0.8, Noise3(P * 0.45 + var_Tex.x)) * (1.0 - smoothstep(1.0, 1.35, r));
	m = max(m, drops * 0.8);
	if (m < 0.004)
		discard;
	out_Color = vec4(m * var_Normal.w, 0.0, 0.0, 0.0);
}
#else
void main()
{
	vec2 uv = (gl_FragCoord.xy - u_Rect.xy) / u_Rect.zw;
	float z = SceneZ(uv);
	vec3 P = u_ViewOrigin + ViewRay(uv) * z;

	vec4 d0 = var_Center;
	vec4 d1 = var_U;
	vec4 d2 = var_V;
	vec4 d3 = var_Normal;
	vec4 d4 = var_Tex;

	vec3 dp = P - d0.xyz;
	if (abs(dot(dp, d3.xyz)) > 2.5)
		discard;
	float s = dot(dp, d1.xyz) / var_Len2.x;
	float t = dot(dp, d2.xyz) / var_Len2.y;
#if defined(WETNESS_MASK)
	// the damp halo: out to the grown quad
	if (abs(s) > 1.2 || abs(t) > 1.2)
		discard;
#else
	if (abs(s) > 1.0 || abs(t) > 1.0)
		discard;
#endif
	// FX-27: a stretch of a trail (code 0.5) is a band round at both ends:
	// the shape's ends at the band's, its middle row stretched between them,
	// swelling and narrowing along it like the drops it is made of (by the
	// distance from where it began, which stays put while it grows)
	if (d4.w > 0.25 && d4.w < 0.75)
	{
		float hu = sqrt(var_Len2.x), hv = sqrt(var_Len2.y), h = max(hv - hu, 0.0);
		float y = t * hv;
		vec3 start = d0.xyz - d2.xyz * (h / hv);
		float k = (y + h) / hu * 0.8 + fract(dot(start, vec3(0.0137, 0.0731, 0.0379))) * 17.0;
		float i = floor(k), f = fract(k);
		float n = mix(fract(sin(i * 12.9898) * 43758.5453), fract(sin((i + 1.0) * 12.9898) * 43758.5453), f * f * (3.0 - 2.0 * f));
		s /= 0.65 + 0.4 * n;
		t = sign(y) * max(abs(y) - h, 0.0) / hu;
	}
	vec2 st = vec2(d1.w, d2.w) + vec2(s, t) * d4.xy;
#if defined(WETNESS_MASK)
	// the shape, and around it the same shape blurred and a fifth larger
	vec2 sth = vec2(d1.w, d2.w) + vec2(s, t) / 1.2 * d4.xy;
	vec2 bh = min(sth, 1.0 - sth);
	float halo = min(bh.x, bh.y) > 0.0 ? textureLod(u_Mask, sth, 3.0).a * smoothstep(0.0, 0.08, min(bh.x, bh.y)) : 0.0;
	float m = 0.0;
	if (st.x >= 0.0 && st.y >= 0.0 && st.x <= 1.0 && st.y <= 1.0 && abs(s) <= 1.0 && abs(t) <= 1.0)
	{
		vec2 border = min(st, 1.0 - st);
		m = texture(u_Mask, st).a * smoothstep(0.0, 0.04, min(border.x, border.y));
	}
	float cover = max(smoothstep(0.0, 0.25, m), 0.6 * smoothstep(0.04, 0.45, halo));
	if (cover < 0.004)
		discard;
	float dome = m > 0.0 ? texture(u_Mask, st, 3.0).a : 0.0;
#else
	if (st.x < 0.0 || st.y < 0.0 || st.x > 1.0 || st.y > 1.0)
		discard;

	// the shape, and a dome inside it from a blurred read of the same shape
	float m = texture(u_Mask, st).a;
	// never a straight cut where a texture's border is not empty
	vec2 border = min(st, 1.0 - st);
	m *= smoothstep(0.0, 0.04, min(border.x, border.y));
	if (m < 0.01)
		discard;
	float dome = texture(u_Mask, st, 3.0).a;
#endif
	float thick = m * (0.4 + 0.6 * dome * dome) * d4.z;
	// a run drains from the top down: the film left above the front thins
	// to a residue that stays a stain (and dries dark), the lower part (and
	// the bead) stays thick longest
	if (d4.w >= 1.0)
	{
		float front = d4.w - 1.0;
		thick *= mix(0.4, 1.0, smoothstep(front - 0.3, front + 0.05, st.y)) * (0.75 + 0.35 * clamp(st.y, 0.0, 1.0));
	}
	// a wall splat drains top down into its runs: 0 at its top, 1 at its
	// bottom along the wall's down; the blood left gathers at the bottom
	else if (d4.w <= -1.0)
	{
		float front = -d4.w - 1.0;
		vec3 down = normalize(vec3(0.0, 0.0, -1.0) + d3.z * d3.xyz);
		float y = clamp(0.5 + 0.5 * dot(dp, down) * inversesqrt(max(var_Len2.x, 1e-4)), 0.0, 1.0);
		thick *= mix(0.45, 1.0, smoothstep(front - 0.3, front + 0.05, y)) * (0.85 + 0.25 * y);
	}
#if defined(WETNESS_MASK)
	// what drained off the top of a run is left damp, not soaked
	float left = m > 0.0 ? clamp(thick / max(m * (0.4 + 0.6 * dome * dome) * d4.z, 1e-4), 0.0, 1.0) : 1.0;
	out_Color = vec4(cover * mix(0.6, 1.0, left) * var_Surf, d3.w * smoothstep(0.12, 0.5, thick), 0.0, 0.0);
#else
	out_Color = vec4(thick, thick * d3.w, thick * d0.w, 0.0);
#endif
}
#endif
