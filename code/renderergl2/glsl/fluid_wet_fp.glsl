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

uniform sampler2D u_Data;
uniform sampler2D u_Mask;

flat in int var_Id;

out vec4 out_Color;

void main()
{
	vec2 uv = (gl_FragCoord.xy - u_Rect.xy) / u_Rect.zw;
	float z = SceneZ(uv);
	vec3 P = u_ViewOrigin + ViewRay(uv) * z;

	vec4 d0 = texelFetch(u_Data, ivec2(0, var_Id), 0);   // centre, dryness
	vec4 d1 = texelFetch(u_Data, ivec2(1, var_Id), 0);   // u half extent, uv offset u
	vec4 d2 = texelFetch(u_Data, ivec2(2, var_Id), 0);   // v half extent, uv offset v
	vec4 d3 = texelFetch(u_Data, ivec2(3, var_Id), 0);   // normal, wetness
	vec4 d4 = texelFetch(u_Data, ivec2(4, var_Id), 0);   // uv scale, thickness, run drain

	vec3 dp = P - d0.xyz;
	if (abs(dot(dp, d3.xyz)) > 2.5)
		discard;
	float s = dot(dp, d1.xyz) / dot(d1.xyz, d1.xyz);
	float t = dot(dp, d2.xyz) / dot(d2.xyz, d2.xyz);
	if (abs(s) > 1.0 || abs(t) > 1.0)
		discard;
	vec2 st = vec2(d1.w, d2.w) + vec2(s, t) * d4.xy;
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
	float thick = m * (0.25 + 0.75 * dome * dome) * d4.z;
	// a run drains from the top down: the film left above the front thins
	// to a faint residue, the lower part (and the bead) stays thick longest
	if (d4.w >= 1.0)
	{
		float front = d4.w - 1.0;
		thick *= mix(0.1, 1.0, smoothstep(front - 0.3, front + 0.05, st.y)) * (0.75 + 0.35 * clamp(st.y, 0.0, 1.0));
	}
	out_Color = vec4(thick, thick * d3.w, thick * d0.w, 0.0);
}
