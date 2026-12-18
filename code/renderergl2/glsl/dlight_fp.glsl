uniform sampler2D u_DiffuseMap;

uniform int       u_AlphaTest;

varying vec2      var_Tex1;
varying vec4      var_Color;
#if defined(USE_DSHADOW)
varying vec3      var_LightVec;
varying vec3      var_Normal;
#endif

void main()
{
	vec4 color = texture2D(u_DiffuseMap, var_Tex1);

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
#if defined(USE_DSHADOW)
	// r_dlightShadows
	vec3 n = normalize(var_Normal);
	gl_FragColor.rgb *= DlightShadow(-var_LightVec, n, dot(n, normalize(var_LightVec)));
#endif
	gl_FragColor.a = alpha;
}
