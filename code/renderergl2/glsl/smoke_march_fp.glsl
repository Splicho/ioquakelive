// Volumetric smoke ray march (cg_smoke 2).
//
// Runs at reduced resolution.  Each pixel walks its view ray through the
// smoke grid up to the scene depth, gathering light scattered towards the
// camera and the glow of hot smoke, and keeps how much of the scene behind
// still shows through.  The result is premultiplied: rgb light, a coverage.
//
// Light (first round): the light grid of the map, ambient plus its directed
// part with a forward scattering phase, which already includes the sun of
// stock maps and stays dark inside buildings; an explicit sun with its
// shadow map where there is one; and emission from temperature.

uniform sampler2D u_ScreenDepthMap;
uniform sampler3D u_Scalar;          // r: density, g: temperature
uniform sampler3D u_Noise;           // tiling detail noise

uniform sampler3D u_GridAmbient;
uniform sampler3D u_GridDirected;
uniform sampler3D u_GridDir;
uniform vec3 u_GridScale;
uniform vec3 u_GridOffset;
uniform vec4 u_LightParams;          // x: grid present, y: light scale, z: ambient floor, w: shadowed directed

uniform sampler2DShadow u_ShadowMap;
uniform sampler2DShadow u_ShadowMap2;
uniform sampler2DShadow u_ShadowMap3;
uniform sampler2DShadow u_ShadowMap4;
uniform mat4 u_ShadowMvp;
uniform mat4 u_ShadowMvp2;
uniform mat4 u_ShadowMvp3;
uniform mat4 u_ShadowMvp4;
uniform vec4 u_SunParams;            // x: shadows on, y: add sun explicitly
uniform vec3 u_SunDir;
uniform vec3 u_SunColor;

uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;
uniform vec3 u_ViewLeft;             // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;               // scaled by tan(fovY / 2)
uniform vec4 u_ViewInfo;             // x: zFar / zNear, y: zFar
uniform vec4 u_DepthRect;            // xy: viewport origin, zw: viewport size, in depth texture coordinates

uniform vec3 u_VolumeMin;
uniform vec3 u_VolumeInvSize;        // 1 / world extent
uniform vec3 u_MarchMin;             // the part of the volume that can hold smoke
uniform vec3 u_MarchMax;
uniform vec4 u_MarchParams;          // x: steps, y: extinction per density per unit, z: jitter seed, w: emission
uniform vec4 u_SmokeColor;           // rgb: albedo, a: detail noise amount

#define MAX_SMOKE_HEADS 16
uniform int  u_NumHeads;
uniform vec4 u_Heads[MAX_SMOKE_HEADS];   // missiles in flight: xyz, radius

in vec2 var_TexCoords;
out vec4 out_Color;

float ViewDistance(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

float sunShadow(vec3 pos)
{
	vec4 sp = u_ShadowMvp * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	sp = u_ShadowMvp2 * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap2, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	sp = u_ShadowMvp3 * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap3, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	sp = u_ShadowMvp4 * vec4(pos, 1.0);
	if (all(lessThan(abs(sp.xyz), vec3(abs(sp.w)))))
		return texture(u_ShadowMap4, sp.xyz * (0.5 / sp.w) + vec3(0.5));
	return 1.0;
}

// Henyey-Greenstein, normalised so isotropic is 1
float phaseHG(float cosTheta, float g)
{
	float g2 = g * g;
	return (1.0 - g2) / pow(1.0 + g2 - 2.0 * g * cosTheta, 1.5);
}

vec3 blackbody(float t)
{
	// dull red to orange to yellow white as it heats up
	t = clamp(t, 0.0, 1.0);
	return vec3(1.0, 0.35, 0.08) * t * t + vec3(0.5, 0.45, 0.3) * t * t * t * t;
}

// interleaved gradient noise: a dither that the eye reads as fine grain
float dither(vec2 p)
{
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main()
{
	vec2 ndc = var_TexCoords * 2.0 - 1.0;
	vec3 dir = u_ViewForward - ndc.x * u_ViewLeft + ndc.y * u_ViewUp;

	// scene depth is distance along the forward axis, which is the ray
	// parameter for this unnormalised direction
	vec2 depthUv = u_DepthRect.xy + var_TexCoords * u_DepthRect.zw;
	float sceneT = ViewDistance(texture(u_ScreenDepthMap, depthUv).r);

	// a missile's glow writes no depth: treat it as a solid ball, so the
	// trail behind it does not swallow it
	for (int h = 0; h < u_NumHeads; h++)
	{
		vec3 rel = u_Heads[h].xyz - u_ViewOrigin;
		float th = dot(rel, dir) / dot(dir, dir);
		vec3 off = rel - dir * th;
		float r = u_Heads[h].w;
		if (th > 0.0 && dot(off, off) < r * r)
			sceneT = min(sceneT, th);
	}

	// clip the ray to the smoke volume
	vec3 invDir = 1.0 / dir;
	vec3 t0 = (u_MarchMin - u_ViewOrigin) * invDir;
	vec3 t1 = (u_MarchMax - u_ViewOrigin) * invDir;
	vec3 tmin = min(t0, t1);
	vec3 tmax = max(t0, t1);
	float tNear = max(max(tmin.x, tmin.y), max(tmin.z, 0.0));
	float tFar = min(min(tmax.x, tmax.y), min(tmax.z, sceneT));

	if (tFar <= tNear)
	{
		out_Color = vec4(0.0);
		return;
	}

	float steps = u_MarchParams.x;
	float dt = (tFar - tNear) / steps;
	float rayLen = length(dir);
	float stepLen = dt * rayLen;
	float jitter = dither(gl_FragCoord.xy + vec2(u_MarchParams.z * 5.588238, 0.0));

	vec3 viewDir = dir / rayLen;
	float transmittance = 1.0;
	vec3 light = vec3(0.0);
	float lightScale = u_LightParams.y;

	for (float i = 0.0; i < steps; i += 1.0)
	{
		float t = tNear + (i + jitter) * dt;
		vec3 pos = u_ViewOrigin + dir * t;
		vec2 s = texture(u_Scalar, (pos - u_VolumeMin) * u_VolumeInvSize).rg;

		if (s.r < 0.003)
			continue;

		// break the voxels up with a little tiling noise
		float detail = texture(u_Noise, pos * (1.0 / 160.0)).r * 0.65 + texture(u_Noise, pos * (1.0 / 61.0)).g * 0.35;
		float density = s.r * max(mix(1.0, detail * 2.2 - 0.1, u_SmokeColor.a), 0.0);

		float sigma = density * u_MarchParams.y;
		float stepT = exp(-sigma * stepLen);

		vec3 scatter = vec3(0.0);
		if (u_LightParams.x <= 0.0)
			scatter = vec3(u_LightParams.z);
		else
		{
			vec3 tc = pos * u_GridScale + u_GridOffset;
			vec3 directed = texture(u_GridDirected, tc).rgb;
			vec3 gdir = texture(u_GridDir, tc).xyz * 2.0 - 1.0;
			float phase = dot(gdir, gdir) > 0.0001 ? phaseHG(dot(viewDir, -normalize(gdir)), 0.3) : 1.0;

			if (u_SunParams.x > 0.0 && u_SunParams.y == 0.0)
				directed *= mix(u_LightParams.w, 1.0, sunShadow(pos));

			// weighted like the six way lit particles of cg_smoke 1, so the
			// two modes sit at the same brightness
			scatter += texture(u_GridAmbient, tc).rgb * 0.6 + directed * (0.3 + 0.7 * phase) * 0.45;
		}
		if (u_SunParams.y > 0.0)
		{
			float sh = u_SunParams.x > 0.0 ? sunShadow(pos) : 1.0;
			scatter += u_SunColor * (sh * phaseHG(dot(viewDir, -u_SunDir), 0.3) * 0.6);
		}

		// the motor of each missile lights the smoke around it, so a rocket
		// inside a cloud still reads as a glow
		vec3 motor = vec3(0.0);
		for (int h = 0; h < u_NumHeads; h++)
		{
			vec3 d = u_Heads[h].xyz - pos;
			motor += vec3(1.0, 0.55, 0.2) * (1500.0 / (dot(d, d) + 400.0));
		}

		// emission grows with density like scattering does, so both share
		// the step integral below
		vec3 src = min(scatter * lightScale, vec3(1.0)) * u_SmokeColor.rgb + motor * u_SmokeColor.rgb
		         + blackbody(s.g) * u_MarchParams.w;
		light += transmittance * src * (1.0 - stepT);
		transmittance *= stepT;

		if (transmittance < 0.01)
			break;
	}

	out_Color = vec4(light, 1.0 - transmittance);
}
