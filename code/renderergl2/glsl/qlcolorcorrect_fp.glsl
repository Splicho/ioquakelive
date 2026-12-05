uniform sampler2D u_TextureMap;

uniform vec4      u_Color;

uniform vec3      u_ColorBlind0;
uniform vec3      u_ColorBlind1;
uniform vec3      u_ColorBlind2;

varying vec2      var_TexCoords;

void main()
{
	vec3 color = texture2D(u_TextureMap, var_TexCoords).rgb;

#if defined(USE_GAMMA)
	color = pow(color, vec3(u_Color.x));
#endif
	color *= u_Color.y;
#if defined(USE_CONTRAST)
	color = mix(vec3(0.5), color, u_Color.z);
#endif

	color = vec3(dot(u_ColorBlind0, color), dot(u_ColorBlind1, color), dot(u_ColorBlind2, color));

	gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
