uniform sampler2D u_ShadowMap;

uniform vec3      u_LightForward;
uniform vec3      u_LightUp;
uniform vec3      u_LightRight;
uniform vec4      u_LightOrigin;
uniform float     u_LightRadius;
uniform vec4      u_EffectParams;  // x: blur radius in shadow map space, y: darkest opacity
#if defined(USE_CONTACT_SHADOW)
// the contact shadows (tr_contactshadow.c) the main pass already applied
uniform sampler2D u_ContactShadowMap;
uniform vec4      u_ContactShadowParams;  // x 1 where they apply, y share of the light they act on
#endif
varying vec3      var_Position;
varying vec3      var_Normal;

void main()
{
	vec3 lightToPos = var_Position - u_LightOrigin.xyz;
	vec2 st = vec2(-dot(u_LightRight, lightToPos), dot(u_LightUp, lightToPos));

	float fade = length(st);

#if defined(USE_DISCARD)
	if (fade >= 1.0)
	{
		discard;
	}
#endif

	fade = clamp(8.0 - fade * 8.0, 0.0, 1.0);

	st = st * 0.5 + vec2(0.5);

#if defined(USE_SOLID_PSHADOWS)
	float intensity = max(sign(u_LightRadius - length(lightToPos)), 0.0);
#else
	float intensity = clamp((1.0 - dot(lightToPos, lightToPos) / (u_LightRadius * u_LightRadius)) * 2.0, 0.0, 1.0);
#endif

	float lightDist = length(lightToPos);
	float dist;

#if defined(USE_DISCARD)
	if (dot(u_LightForward, lightToPos) <= 0.0)
	{
		discard;
	}

	if (dot(var_Normal, lightToPos) > 0.0)
	{
		discard;
	}
#else
	intensity *= max(sign(dot(u_LightForward, lightToPos)), 0.0);
	intensity *= max(sign(-dot(var_Normal, lightToPos)), 0.0);
#endif

	intensity *= fade;

	// How much of a disc around the point the silhouette covers: a wider
	// disc gives the shadow a softer edge.  Golden angle spiral, 16 taps.
	float part = 0.0;
	float radius = max(u_EffectParams.x, 1.0 / 512.0);

	for (int i = 0; i < 16; i++)
	{
		float r = sqrt((float(i) + 0.5) / 16.0) * radius;
		float a = float(i) * 2.39996323;

		part += float(texture2D(u_ShadowMap, st + r * vec2(cos(a), sin(a))).r != 1.0);
	}

	if (part <= 0.0)
	{
		discard;
	}

	// Mostly covered is fully dark; only the outer edge fades, so a soft
	// shadow keeps its weight instead of thinning out.
	intensity *= smoothstep(0.0, 0.6, part / 16.0);

	float darkness = clamp(intensity, 0.0, 1.0) * u_EffectParams.y;

#if defined(USE_CONTACT_SHADOW)
	// The surface was already scaled by the contact shadow, m: blend so the
	// result is the darker of the two shadows, not both on top of each other.
	if (u_ContactShadowParams.x > 0.5)
	{
		float m = mix(1.0, texture2D(u_ContactShadowMap, gl_FragCoord.xy * r_FBufScale).r, u_ContactShadowParams.y);
		darkness = clamp(1.0 - (1.0 - darkness) / max(m, 0.001), 0.0, 1.0);
		if (darkness <= 0.0)
			discard;
	}
#endif

	gl_FragColor.rgb = vec3(0);
	gl_FragColor.a = darkness;
}
