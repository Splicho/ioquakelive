uniform sampler2D u_DiffuseMap;

#if defined(USE_LIGHTMAP)
uniform sampler2D u_LightMap;
#endif

#if defined(USE_NORMALMAP)
uniform sampler2D u_NormalMap;
#endif

#if defined(USE_DELUXEMAP)
uniform sampler2D u_DeluxeMap;
#endif

#if defined(USE_SPECULARMAP)
uniform sampler2D u_SpecularMap;
#endif

#if defined(USE_SHADOWMAP)
uniform sampler2D u_ShadowMap;
#endif

#if defined(USE_CUBEMAP)
uniform samplerCube u_CubeMap;
#endif

#if defined(USE_NORMALMAP) || defined(USE_DELUXEMAP) || defined(USE_SPECULARMAP) || defined(USE_CUBEMAP)
uniform vec4      u_EnableTextures; 
#endif

#if defined(USE_PRIMARY_LIGHT) || defined(USE_SHADOWMAP)
uniform vec3  u_PrimaryLightColor;
uniform vec3  u_PrimaryLightAmbient;
#endif

#if defined(USE_LIGHT) && !defined(USE_FAST_LIGHT)
uniform vec4      u_NormalScale;
uniform vec4      u_SpecularScale;
#endif

#if defined(USE_LIGHT) && !defined(USE_FAST_LIGHT)
#if defined(USE_CUBEMAP)
uniform vec4      u_CubeMapInfo;
#endif
#endif

uniform int       u_AlphaTest;

#if defined(USE_AO) && defined(USE_LIGHT)
// ambient occlusion (tr_ao.c), on the baked light only
uniform sampler2D u_AoMap;
uniform vec4      u_AoParams;  // x 1 where it applies, y detail from the normal map, z 1 multiple bounces
#endif

#if defined(USE_WETNESS)
// FX-42: wet surfaces (r_wetness).  The wetness of each pixel, made from the
// blood stains and the water splashes over the prepass depth (tr_fluid.c):
// r how wet (the gloss level times how far it has dried).
uniform sampler2D u_WetMap;
uniform vec4      u_WetParams;  // x 1 where it applies, y strength (r_wetnessStrength)

float Wetness()
{
	if (u_WetParams.x < 0.5)
		return 0.0;
	return clamp(texture2D(u_WetMap, gl_FragCoord.xy * r_FBufScale).r * u_WetParams.y, 0.0, 1.0);
}
#endif

#if defined(USE_CONTACT_SHADOW)
// contact shadows (tr_contactshadow.c), on the direct light only
uniform sampler2D u_ContactShadowMap;
uniform vec4      u_ContactShadowParams;  // x 1 where they apply, y share of an unsplit light taken as direct, w 1 they were marched toward the sun
#endif

#if defined(USE_SSGI) && defined(USE_LIGHT)
// screen space indirect light (tr_ssgi.c), last frame's, on the diffuse light only
uniform sampler2D u_SsgiMap;
uniform vec4      u_SsgiParams;     // x 1 where it applies
uniform mat4      u_SsgiReproject;  // window position and depth to last frame's uv
#endif

varying vec4      var_TexCoords;

varying vec4      var_Color;
#if (defined(USE_LIGHT) && !defined(USE_FAST_LIGHT))
varying vec4      var_ColorAmbient;
#endif

#if (defined(USE_LIGHT) && !defined(USE_FAST_LIGHT))
varying vec4   var_Normal;
varying vec4   var_Tangent;
varying vec4   var_Bitangent;
#endif

#if defined(USE_LIGHT) && !defined(USE_FAST_LIGHT)
varying vec4      var_LightDir;
#endif

#if defined(USE_EDGECHIP) && defined(USE_LIGHT) && !defined(USE_LIGHT_VECTOR)
varying float     var_EdgeShade;
#endif

#if defined(USE_PRIMARY_LIGHT) || defined(USE_SHADOWMAP)
varying vec4      var_PrimaryLightDir;
#endif

#define EPSILON 0.00000001

#if defined(USE_AO) && defined(USE_LIGHT)
// GTAO's fit of the light that bounces inside a corner, by the albedo
// (Jimenez et al. 2016): bright surfaces lose less than the raw occlusion
vec3 AoMultiBounce(float visibility, vec3 albedo)
{
	vec3 a =  2.0404 * albedo - 0.3324;
	vec3 b = -4.7951 * albedo + 0.6417;
	vec3 c =  2.7552 * albedo + 0.6903;
	return max(vec3(visibility), ((visibility * a + b) * visibility + c) * visibility);
}
#endif

#if defined(USE_CONTACT_SHADOW)
float ContactShadow()
{
	if (u_ContactShadowParams.x < 0.5)
		return 1.0;
	return texture2D(u_ContactShadowMap, gl_FragCoord.xy * r_FBufScale).r;
}
#endif

#if defined(USE_AO) && defined(USE_LIGHT)
vec3 AmbientOcclusion(vec3 albedo, float detail)
{
	if (u_AoParams.x < 0.5)
		return vec3(1.0);
	float visibility = texture2D(u_AoMap, gl_FragCoord.xy * r_FBufScale).r * detail;
	return u_AoParams.z > 0.5 ? AoMultiBounce(visibility, albedo) : vec3(visibility);
}
#endif

#if defined(USE_SSGI) && defined(USE_LIGHT)
// the irradiance (over pi) that bounced off the surfaces around this one,
// found where this fragment was in the frame before
vec3 IndirectLight()
{
	if (u_SsgiParams.x < 0.5)
		return vec3(0.0);
	vec4 q = u_SsgiReproject * vec4(gl_FragCoord.xy * r_FBufScale, gl_FragCoord.z, 1.0);
	if (q.w <= 0.0)
		return vec3(0.0);
	return texture2D(u_SsgiMap, q.xy / q.w).rgb;
}
#endif

#if defined(USE_PARALLAXMAP)
float SampleDepth(sampler2D normalMap, vec2 t)
{
  #if defined(SWIZZLE_NORMALMAP)
	return 1.0 - texture2D(normalMap, t).r;
  #else
	return 1.0 - texture2D(normalMap, t).a;
  #endif
}

float RayIntersectDisplaceMap(vec2 dp, vec2 ds, sampler2D normalMap)
{
	const int linearSearchSteps = 16;
	const int binarySearchSteps = 6;

	float size = 1.0 / float(linearSearchSteps);

	dp -= ds * r_parallaxMapOffset;

	float depth = 0.0;

	float bestDepth = 1.0;

	float texDepth = 0.0;

	float prevT = SampleDepth(normalMap, dp);
	float prevTexDepth = prevT;

	for(int i = 0; i < linearSearchSteps - 1; ++i)
	{
		depth += size;

		float t = SampleDepth(normalMap, dp + ds * depth);

		if(bestDepth > 0.996)
			if(depth >= t)
			{
				bestDepth = depth;
				texDepth = t;
				prevTexDepth = prevT;
			}
		prevT = t;
	}

	depth = bestDepth;

#if !defined (USE_RELIEFMAP)
	float div = 1.0 / (1.0 + (prevTexDepth - texDepth) * float(linearSearchSteps));
	bestDepth -= (depth - size - prevTexDepth) * div;
#else
	for(int i = 0; i < binarySearchSteps; ++i)
	{
		size *= 0.5;

		float t = SampleDepth(normalMap, dp + ds * depth);

		if(depth >= t)
		{
			bestDepth = depth;
			depth -= 2.0 * size;
		}

		depth += size;
	}
#endif

	return bestDepth - r_parallaxMapOffset;
}

float LightRay(vec2 dp, vec2 ds, sampler2D normalMap)
{
	const int linearSearchSteps = 16;

	float size = 1.0 / float(linearSearchSteps);

	float height = 0.0;

	float startDepth = SampleDepth(normalMap, dp);

	for(int i = 0; i < linearSearchSteps - 1; ++i)
	{
		height += size;

		if (startDepth < height)
			return 1.0;

		float t = SampleDepth(normalMap, dp + ds * height);

		if (startDepth > t + height)
			return 0.0;
	}

	return 1.0;
}
#endif

vec3 CalcDiffuse(vec3 diffuseAlbedo, float NH, float EH, float roughness)
{
#if defined(USE_BURLEY)
	float fd90 = -0.5 + EH * EH * roughness;
	float burley = 1.0 + fd90 * 0.04 / NH;
	burley *= burley;
	return diffuseAlbedo * burley;
#else
	return diffuseAlbedo;
#endif
}

vec3 EnvironmentBRDF(float roughness, float NE, vec3 specular)
{
	float v = 1.0 - max(roughness, NE);
	v *= v * v;
	return vec3(v) + specular;
}

vec3 CalcSpecular(vec3 specular, float NH, float EH, float roughness)
{
	float rr = roughness*roughness;
	float rrrr = rr*rr;
	float d = (NH * NH) * (rrrr - 1.0) + 1.0;
	float v = (EH * EH) * (roughness + 0.5) + EPSILON;
	return specular * (rrrr / (4.0 * d * d * v));
}

float CalcLightAttenuation(float point, float normDist)
{
	float attenuation = (0.5 * normDist - 1.5) * point + 1.0;

	#if defined(NO_LIGHT_CLAMP)
	attenuation = max(attenuation, 0.0);
	#else
	attenuation = clamp(attenuation, 0.0, 1.0);
	#endif

	return attenuation;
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

void main()
{
	vec3 viewDir, lightColor, ambientColor, reflectance;
	vec3 L, N, E, H;
	float NL, NH, NE, EH, attenuation;

#if defined(USE_LIGHT) && !defined(USE_FAST_LIGHT)
	vec3 surfNormal = (!gl_FrontFacing ? var_Normal : -var_Normal).xyz;
	mat3 tangentToWorld = mat3(var_Tangent.xyz, var_Bitangent.xyz, surfNormal);
	viewDir = vec3(var_Normal.w, var_Tangent.w, var_Bitangent.w);
	E = normalize(viewDir);
#endif

	lightColor = var_Color.rgb;

#if defined(USE_LIGHTMAP)
	vec4 lightmapColor = texture2D(u_LightMap, var_TexCoords.zw);
  #if defined(RGBM_LIGHTMAP)
	lightmapColor.rgb *= lightmapColor.a;
  #endif
  #if defined(USE_PBR) && !defined(USE_FAST_LIGHT)
	lightmapColor.rgb *= lightmapColor.rgb;
  #endif
	lightColor *= lightmapColor.rgb;
#endif

#if defined(USE_EDGECHIP) && defined(USE_LIGHT) && !defined(USE_LIGHT_VECTOR)
	// the lightmap is the face's: the chamfer's slope darkens it
	lightColor *= var_EdgeShade;
#endif

	vec2 texCoords = var_TexCoords.xy;

#if defined(USE_PARALLAXMAP)
	vec3 offsetDir = E * tangentToWorld;

  #if defined(r_parallaxGrazing)
	// 1/z grows without bound as the view grazes the surface: cap it, and fade the
	// relief out there, where the ray march only smears the texture
	offsetDir.xy *= -u_NormalScale.a / max(offsetDir.z, r_parallaxGrazing) * smoothstep(0.05, r_parallaxGrazing + 0.05, offsetDir.z);
  #else
	offsetDir.xy *= -u_NormalScale.a / offsetDir.z;
  #endif

	texCoords += offsetDir.xy * RayIntersectDisplaceMap(texCoords, offsetDir.xy, u_NormalMap);
#endif

	vec4 diffuse = texture2D(u_DiffuseMap, texCoords);

	float alpha = diffuse.a * var_Color.a;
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

#if defined(USE_LIGHT) && !defined(USE_FAST_LIGHT)
	L = var_LightDir.xyz;
  #if defined(USE_DELUXEMAP)
	L += (texture2D(u_DeluxeMap, var_TexCoords.zw).xyz - vec3(0.5)) * u_EnableTextures.y;
  #endif
	float sqrLightDist = dot(L, L);
	L /= sqrt(sqrLightDist);

  #if defined(USE_LIGHT_VECTOR)
	attenuation  = CalcLightAttenuation(float(var_LightDir.w > 0.0), var_LightDir.w / sqrLightDist);
    #if defined(USE_DSHADOW)
	// r_dlightShadows: the dynamic light's shadow (only its pass sets one)
	if (attenuation > 0.0)
		attenuation *= DlightShadow(-var_LightDir.xyz, surfNormal, dot(surfNormal, L));
    #endif
  #else
	attenuation  = 1.0;
  #endif

  #if defined(USE_NORMALMAP)
    #if defined(SWIZZLE_NORMALMAP)
	N.xy = texture2D(u_NormalMap, texCoords).ag - vec2(0.5);
    #else
	N.xy = texture2D(u_NormalMap, texCoords).rg - vec2(0.5);
    #endif
	N.xy *= u_NormalScale.xy;
	N.z = sqrt(clamp((0.25 - N.x * N.x) - N.y * N.y, 0.0, 1.0));
	N = tangentToWorld * N;
  #else
	N = surfNormal;
  #endif

	N = normalize(N);

  #if defined(USE_WETNESS)
	// a film of water fills the fine relief: the normal map flattens
	// (Lagarde, Water drop 2b - Dynamic rain and its effects, 2013)
	float wet = Wetness();
	N = normalize(mix(N, surfNormal, wet * 0.8));
  #endif

  #if defined(USE_AO)
	// the fine occlusion the normal map knows of: the bottom of a joint
	// (height map) or a face turned away from the surface (normal map)
	float aoDetail = 1.0;
    #if defined(USE_NORMALMAP)
	if (u_AoParams.y > 0.0 && u_EnableTextures.x > 0.5)
	{
      #if defined(USE_PARALLAXMAP)
		float aoHeight = 1.0 - SampleDepth(u_NormalMap, texCoords);
		aoDetail = mix(1.0, smoothstep(0.0, 0.5, aoHeight) * 0.5 + 0.5, u_AoParams.y);
      #else
		// only faces clearly turned away: the walls of a joint, the edge of
		// a rivet; the grain of a flat face keeps its full light
		float aoTilt = clamp(dot(N, surfNormal), 0.0, 1.0);
		aoDetail = mix(1.0, smoothstep(0.5, 0.93, aoTilt) * 0.5 + 0.5, u_AoParams.y);
      #endif
	}
    #endif
  #endif

  #if defined(USE_CONTACT_SHADOW)
	// the contact shadow toward the main light: direct light only
	float contact = ContactShadow();
  #endif

  #if defined(USE_SHADOWMAP) 
	vec2 shadowTex = gl_FragCoord.xy * r_FBufScale;
	float shadowValue = texture2D(u_ShadowMap, shadowTex).r;

    #if defined(USE_CONTACT_SHADOW)
	// one shadow toward the sun: where the sun reaches, the darker of the
	// shadow map and the contact shadow, and nothing more below.  Where the
	// mask is dark the sun's share is gone and the contact shadow stays for
	// the direct share of the baked light below; so it does everywhere when
	// it was marched toward the light grid instead (w 0)
	if (u_ContactShadowParams.w > 0.5)
	{
		float sunlit = shadowValue;
		shadowValue = min(shadowValue, contact);
		contact = mix(contact, 1.0, sunlit);
	}
    #endif

	shadowValue *= clamp(dot(N, var_PrimaryLightDir.xyz), 0.0, 1.0);

    #if defined(SHADOWMAP_MODULATE)
	lightColor *= shadowValue * (1.0 - u_PrimaryLightAmbient.r) + u_PrimaryLightAmbient.r;
    #endif
  #endif

  #if defined(USE_PARALLAXMAP) && defined(USE_PARALLAXMAP_SHADOWS)
	offsetDir = L * tangentToWorld;
	offsetDir.xy *= u_NormalScale.a / offsetDir.z;
	lightColor *= LightRay(texCoords, offsetDir.xy, u_NormalMap);
  #endif

  #if !defined(USE_LIGHT_VECTOR)
	ambientColor = lightColor;
	float surfNL = clamp(dot(surfNormal, L), 0.0, 1.0);

	lightColor *= 0.75;

	lightColor /= max(surfNL, 0.25);

	ambientColor = max(ambientColor - lightColor * surfNL, vec3(0.0));
  #else
	ambientColor = var_ColorAmbient.rgb;
  #endif

  #if defined(USE_AO)
	// baked light only: the lightmap or the light grid, split in its
	// directed and ambient shares, and the cube map reflection.  The sun of
	// r_sunlightMode 2 and the dynamic lights stay as they are.
	vec3 occlusion = AmbientOcclusion(diffuse.rgb, aoDetail);
    #if defined(USE_SHADOWMAP) && defined(SHADOWMAP_MODULATE)
	// here the lightmap was scaled by the sun's shadow: occlude what is left
	// of the ambient share as much, the sunlit share only by the detail
	occlusion = mix(occlusion, vec3(aoDetail), shadowValue * (1.0 - u_PrimaryLightAmbient.r));
    #endif
    #if defined(USE_CONTACT_SHADOW)
	// the direct share: the darker of occlusion and contact shadow, not both
	lightColor *= min(occlusion, vec3(contact));
    #else
	lightColor *= occlusion;
    #endif
	ambientColor *= occlusion;
  #elif defined(USE_CONTACT_SHADOW)
	lightColor *= contact;
  #endif

	NL = clamp(dot(N, L), 0.0, 1.0);
	NE = clamp(dot(N, E), 0.0, 1.0);
	H = normalize(L + E);
	EH = clamp(dot(E, H), 0.0, 1.0);
	NH = clamp(dot(N, H), 0.0, 1.0);

  #if defined(USE_SPECULARMAP)
	vec4 specular = texture2D(u_SpecularMap, texCoords);
  #else
	vec4 specular = vec4(1.0);
  #endif
	specular *= u_SpecularScale;

  #if defined(USE_PBR)
	diffuse.rgb *= diffuse.rgb;
  #endif

  #if defined(USE_PBR)
	float gloss = specular.r;
	float metal = specular.g;
	specular.rgb = metal * diffuse.rgb + vec3(0.04 - 0.04 * metal);
	diffuse.rgb *= 1.0 - metal;
  #else
	float gloss = specular.a;

	diffuse.rgb *= vec3(1.0) - specular.rgb;
  #endif

  #if defined(GLOSS_IS_GLOSS)
	float roughness = exp2(-3.0 * gloss);
  #elif defined(GLOSS_IS_SMOOTHNESS)
	float roughness = 1.0 - gloss;
  #elif defined(GLOSS_IS_ROUGHNESS)
	float roughness = gloss;
  #elif defined(GLOSS_IS_SHININESS)
	float roughness = pow(2.0 / (8190.0 * gloss + 2.0), 0.25);
  #endif

  #if defined(USE_WETNESS)
	if (wet > 0.0)
	{
		// a wet surface: darker where it is porous (rough) and soaks the
		// liquid up, much smoother, and it reflects a little more
		float porosity = smoothstep(0.3, 0.9, roughness);
		diffuse.rgb *= mix(1.0, mix(0.92, 0.68, porosity), wet);
		roughness = mix(roughness, 0.06, wet);
		specular.rgb = mix(specular.rgb, max(specular.rgb * 1.35, vec3(0.04)), wet);
	}
  #endif

	reflectance  = CalcDiffuse(diffuse.rgb, NH, EH, roughness);

  #if defined(r_deluxeSpecular)
    #if defined(USE_LIGHT_VECTOR)
	reflectance += CalcSpecular(specular.rgb, NH, EH, roughness) * r_deluxeSpecular;
    #else
	reflectance += CalcSpecular(specular.rgb, NH, EH, pow(roughness, r_deluxeSpecular));
    #endif
  #endif

	gl_FragColor.rgb  = lightColor   * reflectance * (attenuation * NL);
	gl_FragColor.rgb += ambientColor * diffuse.rgb;

  #if defined(USE_SSGI)
	// the bounce lights the diffuse colour only, like the ambient share
	vec3 indirect = IndirectLight();
    #if defined(USE_PBR)
	indirect *= indirect;
    #endif
	gl_FragColor.rgb += indirect * diffuse.rgb;
  #endif

  #if defined(USE_CUBEMAP)
	reflectance = EnvironmentBRDF(roughness, NE, specular.rgb);

	vec3 R = reflect(E, N);

	vec3 parallax = u_CubeMapInfo.xyz + u_CubeMapInfo.w * viewDir;

  #if defined(USE_BOX_CUBEMAP_PARALLAX)
	vec3 cubeLightColor = hitCube(R * u_CubeMapInfo.w, parallax, u_CubeMapInfo.www, ROUGHNESS_MIPS * roughness, u_CubeMap).rgb * u_EnableTextures.w;
  #else
	vec3 cubeLightColor = textureCubeLod(u_CubeMap, R + parallax, ROUGHNESS_MIPS * roughness).rgb * u_EnableTextures.w;
  #endif

    #if defined(USE_PBR)
	cubeLightColor *= cubeLightColor;
    #endif

    #if defined(USE_AO)
	cubeLightColor *= occlusion;
    #endif

	gl_FragColor.rgb += cubeLightColor * reflectance;
  #endif

  #if defined(USE_PRIMARY_LIGHT) || defined(SHADOWMAP_MODULATE)
	vec3 L2, H2;
	float NL2, EH2, NH2;

	L2 = var_PrimaryLightDir.xyz;

	NL2 = clamp(dot(N, L2), 0.0, 1.0);
	H2 = normalize(L2 + E);
	EH2 = clamp(dot(E, H2), 0.0, 1.0);
	NH2 = clamp(dot(N, H2), 0.0, 1.0);

	reflectance  = CalcSpecular(specular.rgb, NH2, EH2, roughness);

    #if !defined(SHADOWMAP_MODULATE)
	reflectance += CalcDiffuse(diffuse.rgb, NH2, EH2, roughness);
    #endif

	lightColor = u_PrimaryLightColor;

    #if defined(USE_SHADOWMAP)
	lightColor *= shadowValue;
    #elif defined(USE_CONTACT_SHADOW)
	lightColor *= contact;
    #endif

  #if defined(USE_PARALLAXMAP) && defined(USE_PARALLAXMAP_SHADOWS)
	offsetDir = L2 * tangentToWorld;
	offsetDir.xy *= u_NormalScale.a / offsetDir.z;
	lightColor *= LightRay(texCoords, offsetDir.xy, u_NormalMap);
  #endif

	gl_FragColor.rgb += lightColor * reflectance * NL2;
  #endif

  #if defined(USE_PBR)
	gl_FragColor.rgb = sqrt(gl_FragColor.rgb);
  #endif

#else

  #if defined(USE_AO) && defined(USE_LIGHT)
	vec3 occlusion = AmbientOcclusion(diffuse.rgb, 1.0);
  #endif

  #if defined(USE_CONTACT_SHADOW)
	// without USE_LIGHT: the light baked into the vertices (r_vertexLight)
	float contact = ContactShadow();
  #endif

  #if defined(USE_SHADOWMAP) && defined(SHADOWMAP_MODULATE)
	// The fast path has no normals, so the sun's shadow simply scales the
	// baked light: full where the sun reaches, the ambient share in shade.
	float shadowValue = texture2D(u_ShadowMap, gl_FragCoord.xy * r_FBufScale).r;

    #if defined(USE_CONTACT_SHADOW)
	if (u_ContactShadowParams.w > 0.5)
	{
		float sunlit = shadowValue;
		shadowValue = min(shadowValue, contact);
		contact = mix(contact, 1.0, sunlit);
	}
    #endif

    #if defined(USE_AO) && defined(USE_LIGHT)
	// the occlusion takes only the ambient share, not the sun
	lightColor *= shadowValue * (1.0 - u_PrimaryLightAmbient.r) + u_PrimaryLightAmbient.r * occlusion;
	occlusion = vec3(1.0);
    #else
	lightColor *= shadowValue * (1.0 - u_PrimaryLightAmbient.r) + u_PrimaryLightAmbient.r;
    #endif
  #endif

  #if defined(USE_AO) && defined(USE_LIGHT)
    #if defined(USE_CONTACT_SHADOW)
	// the direct share of the baked light: the darker of the two, not both
	lightColor *= mix(occlusion, min(occlusion, vec3(contact)), u_ContactShadowParams.y);
    #else
	lightColor *= occlusion;
    #endif
  #elif defined(USE_CONTACT_SHADOW)
	lightColor *= mix(1.0, contact, u_ContactShadowParams.y);
  #endif

  #if defined(USE_WETNESS) && defined(USE_LIGHT)
	// no normals and no specular here: a wet surface only darkens
	diffuse.rgb *= mix(1.0, 0.8, Wetness());
  #endif

  #if defined(USE_SSGI) && defined(USE_LIGHT)
	lightColor += IndirectLight();
  #endif

	gl_FragColor.rgb = diffuse.rgb * lightColor;

#endif

	gl_FragColor.a = alpha;
}
