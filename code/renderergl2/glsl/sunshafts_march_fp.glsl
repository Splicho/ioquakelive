// Sun shafts, first pass, at reduced resolution.
//
// Default path: single scattering in a thin, slowly drifting haze, ray
// marched from the eye to the first opaque surface.  Each sample asks the sun
// shadow cascades whether the sun reaches that point of air, so the beams are
// exactly the volumes of light that fall through gaps, windows and arches.
// The sun shadow projections are orthographic, so a point's shadow map
// coordinates are linear along the ray: they are worked out once per pixel
// for both ends and interpolated per step.
//
// SCREEN_SPACE: the fallback when there are no sun shadow maps.  It blurs the
// visible sky radially towards the sun, the classic post process god rays.
//
// Output, both paths: r = in-scattered sunlight (sun colour and phase are
// applied by the composite), g = linear scene depth / zFar for the
// depth aware filters downstream.

in vec2 var_TexCoords;
out vec4 out_Color;

uniform sampler2D u_ScreenDepthMap;

uniform vec4 u_ViewInfo;      // x: zFar/zNear, y: zFar, z: time in seconds, w: frame number
uniform vec4 u_DepthRect;     // viewport inside the depth texture: xy origin, zw size, in uv
uniform vec4 u_MarchParams;   // x: max distance, y: extinction per unit (screen: reach), z: steps, w: drift amount

#if defined(SCREEN_SPACE)
uniform vec4 u_SunScreen;     // xy: sun in viewport uv, z: fade, w: width / height
#else
uniform sampler2DShadow u_ShadowMap;
uniform sampler2DShadow u_ShadowMap2;
uniform sampler2DShadow u_ShadowMap3;
uniform sampler2DShadow u_ShadowMap4;
uniform mat4 u_ShadowMvp;
uniform mat4 u_ShadowMvp2;
uniform mat4 u_ShadowMvp3;
uniform mat4 u_ShadowMvp4;

uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;   // unit
uniform vec3 u_ViewRight;     // scaled by tan(fovX / 2)
uniform vec3 u_ViewUp;        // scaled by tan(fovY / 2)
uniform vec3 u_WorldMin;      // the map's bounds: the haze ends there
uniform vec3 u_WorldMax;
#endif

#define SKY_DEPTH 0.99999

// Interleaved gradient noise, shifted every frame so the temporal pass
// averages the jitter away.
float jitter()
{
	vec2 p = gl_FragCoord.xy + 5.588238 * mod(u_ViewInfo.w, 64.0);
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

float viewZ(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

#if defined(SCREEN_SPACE)

void main()
{
	vec2 uv = var_TexCoords;
	float depth = texture(u_ScreenDepthMap, u_DepthRect.xy + uv * u_DepthRect.zw).r;
	int steps = int(u_MarchParams.z);

	vec2 toSun = u_SunScreen.xy - uv;
	vec2 delta = toSun * (u_MarchParams.y / float(steps));
	vec2 p = uv + delta * jitter();

	float acc = 0.0, wsum = 0.0, w = 1.0;
	for (int i = 0; i < steps; i++)
	{
		float inside = float(all(greaterThanEqual(p, vec2(0.0))) && all(lessThanEqual(p, vec2(1.0))));
		float d = texture(u_ScreenDepthMap, u_DepthRect.xy + clamp(p, 0.0, 1.0) * u_DepthRect.zw).r;
		acc += inside * step(SKY_DEPTH, d) * w;
		wsum += w;
		w *= 0.97;
		p += delta;
	}

	float r = acc / max(wsum, 1e-4);
	// wide and soft around the sun, nothing at the far edge of the screen
	float dist = length(toSun * vec2(u_SunScreen.w, 1.0));
	r *= exp(-1.8 * dist) * u_SunScreen.z;

	out_Color = vec4(r, min(viewZ(depth), u_ViewInfo.y) / u_ViewInfo.y, 0.0, 1.0);
}

#else

float hash13(vec3 p)
{
	p = fract(p * 0.1031);
	p += dot(p, p.zyx + 31.32);
	return fract((p.x + p.y) * p.z);
}

float valueNoise(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	return mix(mix(mix(hash13(i), hash13(i + vec3(1, 0, 0)), f.x),
	               mix(hash13(i + vec3(0, 1, 0)), hash13(i + vec3(1, 1, 0)), f.x), f.y),
	           mix(mix(hash13(i + vec3(0, 0, 1)), hash13(i + vec3(1, 0, 1)), f.x),
	               mix(hash13(i + vec3(0, 1, 1)), hash13(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}

// Air density around 1, with large soft clumps carried by a slow wind: this
// is what makes the beams breathe instead of standing still.
float density(vec3 pos, float t)
{
	vec3 q = pos * (1.0 / 380.0) + vec3(0.11, 0.05, 0.02) * t;
	float n = valueNoise(q) * 0.65 + valueNoise(q * 0.37 - vec3(0.03, 0.06, 0.01) * t) * 0.35;
	return mix(1.0, 0.25 + 1.5 * n, u_MarchParams.w);
}

// orthographic shadow coordinates, linear along the ray
float sunVisibility(vec3 s0, vec3 s1, vec3 s2, vec3 s3)
{
	if (all(lessThan(abs(s0), vec3(1.0))))
		return texture(u_ShadowMap, s0 * 0.5 + 0.5);
	if (all(lessThan(abs(s1), vec3(1.0))))
		return texture(u_ShadowMap2, s1 * 0.5 + 0.5);
	if (all(lessThan(abs(s2), vec3(1.0))))
		return texture(u_ShadowMap3, s2 * 0.5 + 0.5);
	if (all(lessThan(abs(s3), vec3(1.0))))
		return texture(u_ShadowMap4, s3 * 0.5 + 0.5);
	return 1.0;
}

void main()
{
	vec2 uv = var_TexCoords;
	float depth = texture(u_ScreenDepthMap, u_DepthRect.xy + uv * u_DepthRect.zw).r;
	float zScene = depth >= SKY_DEPTH ? 1e9 : viewZ(depth);

	// the ray, per unit of view depth
	vec3 dir = u_ViewForward + (uv.x * 2.0 - 1.0) * u_ViewRight + (uv.y * 2.0 - 1.0) * u_ViewUp;
	float dirLen = length(dir);

	int steps = int(u_MarchParams.z);
	float zEnd = min(zScene, u_MarchParams.x / dirLen);

	// leave the map's box and the ray is in the skybox, whose picture
	// already stands for all the air beyond: stop there
	vec3 inv = 1.0 / dir;
	vec3 tA = (u_WorldMin - u_ViewOrigin) * inv;
	vec3 tB = (u_WorldMax - u_ViewOrigin) * inv;
	vec3 tFar = max(tA, tB);
	zEnd = clamp(min(min(tFar.x, tFar.y), tFar.z), 0.0, zEnd);
	float stepZ = zEnd / float(steps);
	float sigma = u_MarchParams.y;
	float t = u_ViewInfo.z;

	vec3 o0 = (u_ShadowMvp  * vec4(u_ViewOrigin, 1.0)).xyz, d0 = (u_ShadowMvp  * vec4(dir, 0.0)).xyz;
	vec3 o1 = (u_ShadowMvp2 * vec4(u_ViewOrigin, 1.0)).xyz, d1 = (u_ShadowMvp2 * vec4(dir, 0.0)).xyz;
	vec3 o2 = (u_ShadowMvp3 * vec4(u_ViewOrigin, 1.0)).xyz, d2 = (u_ShadowMvp3 * vec4(dir, 0.0)).xyz;
	vec3 o3 = (u_ShadowMvp4 * vec4(u_ViewOrigin, 1.0)).xyz, d3 = (u_ShadowMvp4 * vec4(dir, 0.0)).xyz;

	float acc = 0.0;
	float z = stepZ * jitter();
	for (int i = 0; i < steps; i++)
	{
		vec3 pos = u_ViewOrigin + dir * z;
		float vis = sunVisibility(o0 + d0 * z, o1 + d1 * z, o2 + d2 * z, o3 + d3 * z);
		// light scattered at pos, dimmed on its way back to the eye
		acc += vis * density(pos, t) * exp(-sigma * z * dirLen);
		z += stepZ;
	}

	float inscatter = acc * sigma * stepZ * dirLen;

	// the sky already shows a bright sky around the sun: lit air in front
	// of it adds less, or it washes out; the shadowed streaks across it
	// still read
	if (depth >= SKY_DEPTH)
		inscatter *= 0.45;

	out_Color = vec4(inscatter, min(zScene, u_ViewInfo.y) / u_ViewInfo.y, 0.0, 1.0);
}

#endif
