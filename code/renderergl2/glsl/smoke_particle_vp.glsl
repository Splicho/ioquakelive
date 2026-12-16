// Lit smoke particles (cg_smoke 1).
//
// No vertex attributes: every particle is six vertices of a camera facing
// quad and its data comes from a float texture, one row per particle.
// The CPU works out where a particle drifts to (closed form in its age, so
// any frame rate and any demo seek give the same smoke); this shader adds
// the curl noise swirl and gathers the light that reaches the particle,
// split over the six directions of the six way lighting textures.

uniform sampler2D u_ParticleData;   // 4 texels per row, see tr_smoke.c

uniform mat4 u_ModelViewProjection;
uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;
uniform vec3 u_ViewRight;
uniform vec3 u_ViewUp;

// light grid as 3D textures
uniform sampler3D u_GridAmbient;
uniform sampler3D u_GridDirected;
uniform sampler3D u_GridDir;
uniform vec3 u_GridScale;           // texcoord = world * scale + offset
uniform vec3 u_GridOffset;
uniform vec4 u_LightParams;         // x: grid present, y: light scale, z: ambient floor, w: shadowed directed

// sun shadow cascades
uniform sampler2DShadow u_ShadowMap;
uniform sampler2DShadow u_ShadowMap2;
uniform sampler2DShadow u_ShadowMap3;
uniform sampler2DShadow u_ShadowMap4;
uniform mat4 u_ShadowMvp;
uniform mat4 u_ShadowMvp2;
uniform mat4 u_ShadowMvp3;
uniform mat4 u_ShadowMvp4;
uniform vec4 u_SunParams;           // x: shadows on, y: add sun explicitly
uniform vec3 u_SunDir;
uniform vec3 u_SunColor;

#define MAX_SMOKE_DLIGHTS 16
uniform int  u_NumDlights;
uniform vec4 u_Dlights[MAX_SMOKE_DLIGHTS];        // xyz origin, w radius
uniform vec4 u_DlightColors[MAX_SMOKE_DLIGHTS];   // rgb, w unused

out vec2  var_Tex0;
out vec2  var_Tex1;
out float var_Blend;
out float var_Alpha;
out float var_Soft;
out float var_ViewDepth;
out float var_Radius;
out vec3  var_Heat;
out vec3  var_Ambient;
out vec3  var_LRight;
out vec3  var_LLeft;
out vec3  var_LTop;
out vec3  var_LBottom;
out vec3  var_LFront;
out vec3  var_LBack;
out vec3  var_World;
out vec2  var_Corner;

vec3 hash33(vec3 p)
{
	p = fract(p * vec3(0.1031, 0.1030, 0.0973));
	p += dot(p, p.yxz + 33.33);
	return fract((p.xxy + p.yxx) * p.zyx);
}

// value noise, three independent channels
vec3 noise3(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	vec3 a = mix(mix(mix(hash33(i),                   hash33(i + vec3(1, 0, 0)), f.x),
	                 mix(hash33(i + vec3(0, 1, 0)),   hash33(i + vec3(1, 1, 0)), f.x), f.y),
	             mix(mix(hash33(i + vec3(0, 0, 1)),   hash33(i + vec3(1, 0, 1)), f.x),
	                 mix(hash33(i + vec3(0, 1, 1)),   hash33(i + vec3(1, 1, 1)), f.x), f.y), f.z);
	return a * 2.0 - 1.0;
}

// curl of a noise potential: divergence free, so the swirl neither bunches
// nor thins the smoke out
vec3 curlNoise(vec3 p)
{
	const float e = 0.15;
	vec3 dx = noise3(p + vec3(e, 0, 0)) - noise3(p - vec3(e, 0, 0));
	vec3 dy = noise3(p + vec3(0, e, 0)) - noise3(p - vec3(0, e, 0));
	vec3 dz = noise3(p + vec3(0, 0, e)) - noise3(p - vec3(0, 0, e));
	return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) / (2.0 * e);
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

vec3 g_right, g_up, g_front;

// Squared weights keep a light's energy the same whatever its direction.
void addLight(vec3 toLight, vec3 color)
{
	float x = dot(toLight, g_right);
	float y = dot(toLight, g_up);
	float z = dot(toLight, g_front);
	var_LRight  += color * (x > 0.0 ? x * x : 0.0);
	var_LLeft   += color * (x < 0.0 ? x * x : 0.0);
	var_LTop    += color * (y > 0.0 ? y * y : 0.0);
	var_LBottom += color * (y < 0.0 ? y * y : 0.0);
	var_LFront  += color * (z > 0.0 ? z * z : 0.0);
	var_LBack   += color * (z < 0.0 ? z * z : 0.0);
}

void main()
{
	int particle = gl_VertexID / 6;
	int corner = gl_VertexID - particle * 6;

	vec4 d0 = texelFetch(u_ParticleData, ivec2(0, particle), 0);  // base position, radius
	vec4 d1 = texelFetch(u_ParticleData, ivec2(1, particle), 0);  // noise seed position, swirl amplitude
	vec4 d2 = texelFetch(u_ParticleData, ivec2(2, particle), 0);  // life fraction, alpha, rotation, heat
	vec4 d3 = texelFetch(u_ParticleData, ivec2(3, particle), 0);  // age in seconds, half length of a stretched one

	vec3 center = d0.xyz + curlNoise(d1.xyz + vec3(0.0, 0.0, d3.x * 0.45)) * d1.w;
	float radius = d0.w;

	vec2 c;
	if (corner == 0)      c = vec2(-1.0, -1.0);
	else if (corner == 1) c = vec2( 1.0, -1.0);
	else if (corner == 2) c = vec2( 1.0,  1.0);
	else if (corner == 3) c = vec2(-1.0, -1.0);
	else if (corner == 4) c = vec2( 1.0,  1.0);
	else                  c = vec2(-1.0,  1.0);

	float cr = cos(d2.z), sr = sin(d2.z);
	g_right = cr * u_ViewRight + sr * u_ViewUp;
	g_up    = -sr * u_ViewRight + cr * u_ViewUp;
	g_front = -u_ViewForward;

	// the flipbook frames keep inside a disc of 0.96: no need to draw past it
	c *= 0.96;
	var_Corner = c;

	vec3 world = center + (c.x * g_right + c.y * g_up) * radius;

	// a segment of a shot trail: the quad stretched along the trail (d3.yzw,
	// half its length) and as wide as the radius across it, facing the camera
	if (dot(d3.yzw, d3.yzw) > 0.0001)
	{
		vec3 along = d3.yzw;
		vec3 across = cross(normalize(along), center - u_ViewOrigin);
		if (dot(across, across) < 0.0001)
			across = u_ViewUp;
		world = center + c.x * (along + normalize(along) * radius) + c.y * normalize(across) * radius;
	}
	gl_Position = u_ModelViewProjection * vec4(world, 1.0);
	var_World = world;

	// flipbook: 4x4 frames, young to old, neighbours crossfaded
	float frame = clamp(d2.x, 0.0, 1.0) * 15.0;
	float f0 = floor(frame);
	float f1 = min(f0 + 1.0, 15.0);
	vec2 uv = vec2(c.x * 0.5 + 0.5, 0.5 - c.y * 0.5);   // c is already inside the frame
	var_Tex0 = (vec2(mod(f0, 4.0), floor(f0 / 4.0)) + uv) * 0.25;
	var_Tex1 = (vec2(mod(f1, 4.0), floor(f1 / 4.0)) + uv) * 0.25;
	var_Blend = frame - f0;

	var_Alpha = d2.y;
	var_ViewDepth = dot(world - u_ViewOrigin, u_ViewForward);
	var_Radius = radius;
	// a negative heat marks the thin smoke of guns and shots: no glow, and
	// a soft round falloff instead of the flipbook's puff edge
	var_Heat = vec3(1.0, 0.42, 0.10) * max(d2.w, 0.0) * 3.0;
	var_Soft = d2.w < 0.0 ? 1.0 : 0.0;

	// light
	var_LRight = var_LLeft = var_LTop = var_LBottom = var_LFront = var_LBack = vec3(0.0);

	vec3 ambient = vec3(0.0);
	if (u_LightParams.x <= 0.0)
		ambient = vec3(u_LightParams.z);
	else
	{
		vec3 tc = center * u_GridScale + u_GridOffset;
		vec3 directed = texture(u_GridDirected, tc).rgb;
		vec3 dir = texture(u_GridDir, tc).xyz * 2.0 - 1.0;

		ambient += texture(u_GridAmbient, tc).rgb;

		// the light grid already holds the sun of stock maps: shade that
		// part with the sun shadow map, which is far sharper than the grid
		if (u_SunParams.x > 0.0 && u_SunParams.y == 0.0)
			directed *= mix(u_LightParams.w, 1.0, sunShadow(center));

		if (dot(dir, dir) > 0.0001)
			addLight(normalize(dir), directed);
		else
			ambient += directed * 0.5;
	}

	if (u_SunParams.y > 0.0)
	{
		float s = u_SunParams.x > 0.0 ? sunShadow(center) : 1.0;
		addLight(u_SunDir, u_SunColor * s);
	}

	for (int i = 0; i < u_NumDlights; i++)
	{
		vec3 delta = u_Dlights[i].xyz - center;
		float dist = length(delta);
		float r = u_Dlights[i].w;
		// the falloff models get from dynamic lights, softened (a puff is
		// not a surface facing the light) and faded out at the radius
		float atten = 1.2 * r * r / max(dist * dist, 64.0 * 64.0) / 255.0;
		atten *= 1.0 - smoothstep(r * 0.5, r * 1.1, dist);
		if (atten > 0.0)
			addLight(delta / max(dist, 0.001), u_DlightColors[i].rgb * atten);
	}

	var_Ambient = ambient * u_LightParams.y;
	var_LRight  *= u_LightParams.y;
	var_LLeft   *= u_LightParams.y;
	var_LTop    *= u_LightParams.y;
	var_LBottom *= u_LightParams.y;
	var_LFront  *= u_LightParams.y;
	var_LBack   *= u_LightParams.y;
}
