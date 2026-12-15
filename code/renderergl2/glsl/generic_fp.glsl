uniform sampler2D u_DiffuseMap;

uniform int       u_AlphaTest;

#if defined(USE_AO)
// ambient occlusion (tr_ao.c): set on lightmap and light grid stages only
uniform sampler2D u_AoMap;
uniform vec4      u_AoParams;  // x 1 where it applies, z 1 multiple bounces
#endif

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

#if defined(USE_AO)
	if (u_AoParams.x > 0.5)
	{
		float v = texture2D(u_AoMap, gl_FragCoord.xy * r_FBufScale).r;
		// GTAO's multiple bounce fit for a mid grey: the albedo is in
		// another stage
		if (u_AoParams.z > 0.5)
			v = max(v, ((v * 0.4838 - 1.2763) * v + 1.7924) * v);
		gl_FragColor.rgb *= v;
	}
#endif
	gl_FragColor.a = alpha;
}
