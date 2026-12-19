// Material pass of the screen space reflections (r_ssr).
//
// out_Color (RGB10_A2): xy world normal, octahedral; z roughness the
//                        reflection is blurred by; a 1 where something drew.
// out_Cube  (RGBA16F):  rgb the cube map reflection the main pass adds here,
//                        so the reflection pass can swap it for what it finds
//                        on screen; a how much the surface reflects (F0), 0
//                        for no screen space reflection at all.
//
// The cube map term is lightall's own, worked out the same way from the same
// inputs (the _s map or the shader's base specular, the surface's probe and
// its parallax), but from the vertex normal: whatever the normal map adds to
// it stays in the image as detail.

uniform sampler2D u_DiffuseMap;
uniform sampler2D u_SpecularMap;

#if defined(USE_CUBEMAP)
uniform samplerCube u_CubeMap;
uniform vec4      u_CubeMapInfo;
#endif

uniform vec4      u_EnableTextures;  // z: an _s map is bound, w: the main pass adds a cube map reflection here
uniform vec4      u_SpecularScale;
uniform vec4      u_EffectParams;    // z 0: x F0 and y roughness from the shader name; z 1: from the _s map, its roughness remapped as (r - x) * y; w: F0 scale
uniform int       u_AlphaTest;

#if defined(USE_WETNESS)
// FX-42: the wetness mask (tr_fluid.c), r how wet, g how much of it is blood
// that shades its own sheen (fluid_stain_fp): there the screen reflection
// is left to the blood.  x of the params 1 when the mask is valid.
uniform sampler2D u_WetMap;
uniform vec4      u_WetParams;
#endif

varying vec2      var_DiffuseTex;
varying float     var_Alpha;
varying vec3      var_Normal;
varying vec3      var_ViewDir;

out vec4 out_Cube;

vec2 OctEncode(vec3 n)
{
	n /= abs(n.x) + abs(n.y) + abs(n.z);
	vec2 e = n.xy;
	if (n.z < 0.0)
		e = (1.0 - abs(e.yx)) * vec2(e.x >= 0.0 ? 1.0 : -1.0, e.y >= 0.0 ? 1.0 : -1.0);
	return e;
}

float GlossToRoughness(float gloss)
{
#if defined(GLOSS_IS_GLOSS)
	return exp2(-3.0 * gloss);
#elif defined(GLOSS_IS_SMOOTHNESS)
	return 1.0 - gloss;
#elif defined(GLOSS_IS_ROUGHNESS)
	return gloss;
#else
	return pow(2.0 / (8190.0 * gloss + 2.0), 0.25);
#endif
}

#if defined(USE_CUBEMAP)
vec3 EnvironmentBRDF(float roughness, float NE, vec3 specular)
{
	float v = 1.0 - max(roughness, NE);
	v *= v * v;
	return vec3(v) + specular;
}

#if defined(USE_BOX_CUBEMAP_PARALLAX)
vec4 hitCube(vec3 ray, vec3 pos, vec3 invSize, float lod, samplerCube tex)
{
	vec3 scale = (sign(ray) - pos) / ray;

	float minScale = min(min(scale.x, scale.y), scale.z);

	vec3 tc = pos + ray * minScale;

	if (any(greaterThan(abs(tc), vec3(1.00001))))
		return vec4(0.0);

	return vec4(textureCubeLod(tex, tc, lod).rgb, 1.0);
}
#endif
#endif

void main()
{
	vec4 diffuse = texture2D(u_DiffuseMap, var_DiffuseTex);

	float alpha = diffuse.a * var_Alpha;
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

	// the same facing convention as lightall
	vec3 N = normalize(!gl_FrontFacing ? var_Normal : -var_Normal);

	vec4 specular = u_EnableTextures.z > 0.5 ? texture2D(u_SpecularMap, var_DiffuseTex) : vec4(1.0);
	specular *= u_SpecularScale;

	float f0, roughness;
	if (u_EffectParams.x < 0.0)
	{
		// FX-42: a surface that reflects only where it is wet
		f0 = 0.0;
		roughness = 1.0;
	}
	else if (u_EffectParams.z > 0.5)
	{
		f0 = max(specular.r, max(specular.g, specular.b));
		roughness = clamp((GlossToRoughness(specular.a) - u_EffectParams.x) * u_EffectParams.y, 0.0, 1.0);
	}
	else
	{
		f0 = u_EffectParams.x;
		roughness = u_EffectParams.y;
	}

	// the cube map term below is lightall's: the same wet roughness and F0
	float cubeGlossRoughness = GlossToRoughness(specular.a);
#if defined(USE_WETNESS)
	if (u_WetParams.x > 0.5)
	{
		vec4 wetMask = texture2D(u_WetMap, gl_FragCoord.xy * r_FBufScale);
		float wet = clamp(wetMask.r * u_WetParams.y, 0.0, 1.0);
		if (wet > 0.0)
		{
			// as lightall: smoother, a little more reflective
			cubeGlossRoughness = mix(cubeGlossRoughness, 0.06, wet);
			specular.rgb = mix(specular.rgb, max(specular.rgb * 1.35, vec3(0.04)), wet);
			// the reflection pass: a water film, not over blood that has its own
			float film = wet * (1.0 - wetMask.g);
			roughness = mix(roughness, 0.06, film);
			f0 = mix(f0, max(f0 * 1.35, 0.04), film);
		}
	}
#endif
	if (u_EffectParams.x < 0.0 && f0 <= 0.0)
		discard;

	vec3 cubeTerm = vec3(0.0);
#if defined(USE_CUBEMAP)
	if (u_EnableTextures.w > 0.5)
	{
		vec3 E = normalize(var_ViewDir);
		float NE = clamp(dot(N, E), 0.0, 1.0);
		float cubeRoughness = cubeGlossRoughness;
		vec3 R = reflect(E, N);
		vec3 parallax = u_CubeMapInfo.xyz + u_CubeMapInfo.w * var_ViewDir;

  #if defined(USE_BOX_CUBEMAP_PARALLAX)
		vec3 cube = hitCube(R * u_CubeMapInfo.w, parallax, u_CubeMapInfo.www, ROUGHNESS_MIPS * cubeRoughness, u_CubeMap).rgb;
  #else
		vec3 cube = textureCubeLod(u_CubeMap, R + parallax, ROUGHNESS_MIPS * cubeRoughness).rgb;
  #endif
		cubeTerm = cube * EnvironmentBRDF(cubeRoughness, NE, specular.rgb);
	}
#endif

	gl_FragColor = vec4(OctEncode(N) * 0.5 + 0.5, clamp(roughness, 0.0, 1.0), 1.0);
	out_Cube = vec4(cubeTerm, clamp(f0 * u_EffectParams.w, 0.0, 1.0));
}
