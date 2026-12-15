// Sun shafts: one triangle that covers the viewport, from gl_VertexID alone.
//
// PASS_DUST: one point per mote of dust instead.  The motes fill a box that
// follows the camera but stay put in the world (they wrap around its sides),
// drift slowly, and only show where the sun shadow cascades say the sun
// reaches them, so they glint inside the shafts and nowhere else.

out vec2 var_TexCoords;

#if defined(PASS_DUST)

out vec3 var_Color;

uniform sampler2D u_ScreenDepthMap;
uniform sampler2DShadow u_ShadowMap;
uniform sampler2DShadow u_ShadowMap2;
uniform sampler2DShadow u_ShadowMap3;
uniform sampler2DShadow u_ShadowMap4;
uniform mat4 u_ShadowMvp;
uniform mat4 u_ShadowMvp2;
uniform mat4 u_ShadowMvp3;
uniform mat4 u_ShadowMvp4;
uniform mat4 u_ViewProj;

uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;   // unit
uniform vec3 u_SunDir;
uniform vec4 u_ViewInfo;      // x: zFar/zNear, y: zFar, z: time in seconds, w: pixels per unit at depth 1
uniform vec4 u_DepthRect;     // viewport inside the depth texture: xy origin, zw size, in uv
uniform vec4 u_DustParams;    // x: half size of the box, y: radius of a mote, z: brightness
uniform vec4 u_Color;         // rgb: sun colour

uint hash(uint x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

vec3 random3(uint i)
{
	return vec3(hash(i * 3u), hash(i * 3u + 1u), hash(i * 3u + 2u)) * (1.0 / 4294967296.0);
}

float sunVisibility(vec3 p)
{
	vec3 s;
	s = (u_ShadowMvp * vec4(p, 1.0)).xyz;
	if (all(lessThan(abs(s), vec3(1.0))))
		return texture(u_ShadowMap, s * 0.5 + 0.5);
	s = (u_ShadowMvp2 * vec4(p, 1.0)).xyz;
	if (all(lessThan(abs(s), vec3(1.0))))
		return texture(u_ShadowMap2, s * 0.5 + 0.5);
	s = (u_ShadowMvp3 * vec4(p, 1.0)).xyz;
	if (all(lessThan(abs(s), vec3(1.0))))
		return texture(u_ShadowMap3, s * 0.5 + 0.5);
	s = (u_ShadowMvp4 * vec4(p, 1.0)).xyz;
	if (all(lessThan(abs(s), vec3(1.0))))
		return texture(u_ShadowMap4, s * 0.5 + 0.5);
	return 1.0;
}

void main()
{
	uint id = uint(gl_VertexID);
	vec3 r = random3(id);
	vec3 q = random3(id + 0x9e3779u);
	float t = u_ViewInfo.z;
	float range = u_DustParams.x;
	vec3 box = vec3(2.0, 2.0, 1.2) * range;

	// a slow breeze and a lazy wander of its own
	vec3 drift = vec3(2.2, 1.3, -0.5) * t + sin(t * (0.15 + 0.3 * q) + 6.2832 * r.zxy) * vec3(10.0, 10.0, 6.0);
	vec3 p = r * box + drift;
	p = u_ViewOrigin + (fract((p - u_ViewOrigin) / box) - 0.5) * box;

	vec3 toP = p - u_ViewOrigin;
	float dist = length(toP);
	float z = dot(toP, u_ViewForward);
	vec4 clip = u_ViewProj * vec4(p, 1.0);

	var_TexCoords = vec2(0.0);
	var_Color = vec3(0.0);
	gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
	gl_PointSize = 1.0;

	if (z < 8.0 || any(greaterThan(abs(clip.xy), vec2(clip.w))))
		return;

	// behind the scene: hidden
	vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
	float depth = textureLod(u_ScreenDepthMap, u_DepthRect.xy + uv * u_DepthRect.zw, 0.0).r;
	if (depth < 0.99999 && z > u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth))
		return;

	float vis = sunVisibility(p);
	if (vis < 0.02)
		return;

	// strongly forward scattering: dust flares when you look into the sun
	float c = dot(toP / dist, u_SunDir);
	float hg = 0.51 / pow(1.49 - 1.4 * c, 1.5);
	float phase = 0.25 + 0.75 * min(hg, 10.0) * 0.3;

	float fade = smoothstep(14.0, 48.0, dist) * (1.0 - smoothstep(0.55 * range, range, dist));
	float twinkle = 0.65 + 0.35 * sin(t * (0.7 + 2.0 * q.x) + 6.2832 * q.y);

	// tiny and far: keep the light, not the size
	float px = u_DustParams.y * (0.6 + 0.8 * q.z) * u_ViewInfo.w / z;
	float size = max(px, 1.25);
	float energy = (px * px) / (size * size);

	var_Color = u_Color.rgb * (vis * phase * fade * twinkle * energy * u_DustParams.z);
	gl_PointSize = 2.0 * size;
	gl_Position = clip;
}

#else

void main()
{
	vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
	var_TexCoords = p;
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}

#endif
