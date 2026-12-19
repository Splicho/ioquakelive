uniform sampler2D u_DiffuseMap;

uniform int       u_AlphaTest;

#if defined(USE_AO)
// ambient occlusion (tr_ao.c): set on lightmap and light grid stages only
uniform sampler2D u_AoMap;
uniform vec4      u_AoParams;  // x 1 where it applies, z 1 multiple bounces
#endif

#if defined(USE_CONTACT_SHADOW)
// contact shadows (tr_contactshadow.c): set on lightmap and light grid stages only
uniform sampler2D u_ContactShadowMap;
uniform vec4      u_ContactShadowParams;  // x 1 where they apply, y share of the light taken as direct, z 1 a shadow decal (blob shadow), w 1 the occlusion took its share first (2 with multiple bounce)

// a shadow decal: what the main pass took of the contact shadow c; with r_ao
// it took min(occlusion, c), so beyond the occlusion only min(ao, c) / ao
float ContactBeyondOcclusion(float c)
{
  #if defined(USE_AO)
	if (u_ContactShadowParams.w > 0.5)
	{
		float v = texture2D(u_AoMap, gl_FragCoord.xy * r_FBufScale).r;
		if (u_ContactShadowParams.w > 1.5)
			v = max(v, ((v * 0.4838 - 1.2763) * v + 1.7924) * v);
		return min(v, c) / max(v, 0.001);
	}
  #endif
	return c;
}
#endif

#if defined(USE_SSGI)
// screen space indirect light (tr_ssgi.c), last frame's: set on stages lit by
// the lightmap, the vertices or the light grid only
uniform sampler2D u_SsgiMap;
uniform vec4      u_SsgiParams;     // x 1 where it applies, y 1 the texture is the light (lightmap), 0 the surface's colour
uniform mat4      u_SsgiReproject;  // window position and depth to last frame's uv
#endif

// soft sprites (tr_softsprites.c): a blended sprite fades where it meets the
// scene behind it instead of being cut along a line
uniform sampler2D u_SoftDepthMap;
uniform vec4      u_SoftParams;  // x 1 / fade distance (0 off), y 0 fade alpha, 1 colour and alpha, 2 colour to white, 3 debug
uniform vec4      u_ViewInfo;    // x zFar / zNear, y zFar, zw 1 / depth texture size

varying vec2      var_DiffuseTex;

varying vec4      var_Color;

void main()
{
	vec4 color  = texture2D(u_DiffuseMap, var_DiffuseTex);

	float alpha = color.a * var_Color.a;
	if (u_AlphaTest == 1)
	{
		if (alpha == 0.0)
			discard;
	}
	else if (u_AlphaTest == 2)
	{
		if (alpha >= 0.5)
			discard;
	}
	else if (u_AlphaTest == 3)
	{
		if (alpha < 0.5)
			discard;
	}

	gl_FragColor.rgb = color.rgb * var_Color.rgb;

	float occlusion = 1.0;
#if defined(USE_AO)
	if (u_AoParams.x > 0.5)
	{
		float v = texture2D(u_AoMap, gl_FragCoord.xy * r_FBufScale).r;
		// GTAO's multiple bounce fit for a mid grey: the albedo is in
		// another stage
		if (u_AoParams.z > 0.5)
			v = max(v, ((v * 0.4838 - 1.2763) * v + 1.7924) * v);
		occlusion = v;
	}
#endif
#if defined(USE_CONTACT_SHADOW)
	if (u_ContactShadowParams.x > 0.5)
	{
		// the direct share takes the darker of occlusion and contact shadow,
		// never both; the ambient share the occlusion alone
		float raw = texture2D(u_ContactShadowMap, gl_FragCoord.xy * r_FBufScale).r;
		if (u_ContactShadowParams.z > 0.5)
		{
			// a blob shadow, blended dst * (1 - src): the surface below
			// already took the contact shadow m, so take away only what the
			// blob would darken beyond it
			float m = mix(1.0, ContactBeyondOcclusion(raw), u_ContactShadowParams.y);
			gl_FragColor.rgb = vec3(1.0) - min(vec3(1.0), (vec3(1.0) - gl_FragColor.rgb) / max(m, 0.001));
		}
		else
			occlusion = mix(occlusion, min(occlusion, raw), u_ContactShadowParams.y);
	}
#endif
	gl_FragColor.rgb *= occlusion;
#if defined(USE_SSGI)
	if (u_SsgiParams.x > 0.5)
	{
		vec4 q = u_SsgiReproject * vec4(gl_FragCoord.xy * r_FBufScale, gl_FragCoord.z, 1.0);
		vec3 indirect = q.w > 0.0 ? texture2D(u_SsgiMap, q.xy / q.w).rgb : vec3(0.0);
		// added to the light: a lightmap stage takes it as it is, the
		// diffuse stage after multiplies it; a lit colour stage multiplies it here
		gl_FragColor.rgb += u_SsgiParams.y > 0.5 ? indirect : indirect * color.rgb;
	}
#endif
	if (u_SoftParams.x > 0.0)
	{
		float fragZ  = u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, gl_FragCoord.z);
		float sceneZ = u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, texture2D(u_SoftDepthMap, gl_FragCoord.xy * u_ViewInfo.zw).r);
		// also off the near plane, which cuts a sprite the camera is in
		float soft = clamp((sceneZ - fragZ) * u_SoftParams.x, 0.0, 1.0)
		           * clamp((fragZ - u_ViewInfo.y / u_ViewInfo.x) * u_SoftParams.x, 0.0, 1.0);
		soft = soft * soft * (3.0 - 2.0 * soft);
		if (u_SoftParams.y < 0.5)
			alpha *= soft;
		else if (u_SoftParams.y < 1.5)
		{
			gl_FragColor.rgb *= soft;
			alpha *= soft;
		}
		else if (u_SoftParams.y < 2.5)
			gl_FragColor.rgb = mix(vec3(1.0), gl_FragColor.rgb, soft);
		else
		{
			// r_softSprites 2: what fades and what does not
			gl_FragColor.rgb = vec3(1.0 - soft, soft, 0.0);
			alpha = 1.0;
		}
	}
	gl_FragColor.a = alpha;
}
