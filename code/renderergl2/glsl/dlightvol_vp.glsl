// Glow of the dynamic lights in the air (FX-35): one triangle that covers the
// viewport, from gl_VertexID alone.
//
// PASS_SCATTER also tests, once per light, whether the eye sees the light:
// the scene depth on a small disc around its projected centre against the
// light's own depth.  Every vertex gets the same answer, so the fragments
// take it flat: the fraction of the disc that sees the light, which fades
// a light that went behind a wall instead of letting it glow through.

out vec2 var_TexCoords;

#if defined(PASS_SCATTER)

flat out vec4 var_Vis0;   // lights 0-3: how much of each the eye sees
flat out vec4 var_Vis1;   // lights 4-7

uniform sampler2D u_ScreenDepthMap;

uniform vec4 u_ViewInfo;    // x: zFar/zNear, y: zFar
uniform vec4 u_FullRect;    // the viewport in the depth texture, pixels: xy origin, zw size
uniform vec4 u_Counts;      // x: lights, y: viewport width / height

uniform vec4 u_DlightPos[MAX_LIGHTS];   // xyz origin, w: radius^2
uniform vec4 u_DlightProj[MAX_LIGHTS];  // xy: centre in viewport uv, z: view depth, w: disc radius in uv (x), <= 0 no test

// the centre and a ring of twelve around it, at two radii
const vec2 disc[12] = vec2[](
	vec2( 1.0,  0.0), vec2( 0.5,  0.866), vec2(-0.5,  0.866),
	vec2(-1.0,  0.0), vec2(-0.5, -0.866), vec2( 0.5, -0.866),
	vec2( 0.433,  0.25), vec2( 0.0,  0.5), vec2(-0.433,  0.25),
	vec2(-0.433, -0.25), vec2( 0.0, -0.5), vec2( 0.433, -0.25));

float SceneDepth(vec2 uv)
{
	ivec2 lo = ivec2(u_FullRect.xy);
	ivec2 px = clamp(ivec2(u_FullRect.xy + uv * u_FullRect.zw), lo, lo + ivec2(u_FullRect.zw) - 1);
	float d = texelFetch(u_ScreenDepthMap, px, 0).r;
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, d);
}

float Seen(vec2 uv, float lightZ, float margin)
{
	float z = SceneDepth(uv);
	// the view weapon is drawn squeezed against the eye: it hides nothing
	if (z < 4.0)
		return 1.0;
	// a surface up to half the margin in front of the centre still shows it
	// (the rocket's own model, the wall an impact light sits on)
	return clamp((z - lightZ + margin) / (0.5 * margin), 0.0, 1.0);
}

float Visibility(int l)
{
	if (l >= int(u_Counts.x))
		return 0.0;

	vec4 pr = u_DlightProj[l];
	if (pr.w <= 0.0)
		return 1.0;

	float margin = clamp(0.1 * sqrt(u_DlightPos[l].w), 12.0, 40.0);
	vec2 r = vec2(pr.w, pr.w * u_Counts.y);
	float seen = Seen(pr.xy, pr.z, margin);
	for (int i = 0; i < 12; i++)
		seen += Seen(pr.xy + disc[i] * r, pr.z, margin);
	return seen * (1.0 / 13.0);
}

#endif

void main()
{
	vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
	var_TexCoords = p;
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);

#if defined(PASS_SCATTER)
	var_Vis0 = vec4(Visibility(0), Visibility(1), Visibility(2), Visibility(3));
	var_Vis1 = vec4(Visibility(4), Visibility(5), Visibility(6), Visibility(7));
#endif
}
