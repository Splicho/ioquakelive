// Liquid gore (tr_fluid.c): what every fluid program shares.  Put in front
// of each fragment shader (and the mist vertex shader) by tr_fluid.c.

uniform sampler2D u_SceneDepth;   // depth copy, full resolution
uniform sampler2D u_SceneColor;   // colour copy, full resolution

uniform mat4 u_MVP;
uniform vec3 u_ViewOrigin;
uniform vec3 u_ViewForward;
uniform vec3 u_ViewRight;
uniform vec3 u_ViewUp;
uniform vec4 u_ViewInfo;          // x: zFar / zNear, y: zFar, z: time in s, w: quality
uniform vec4 u_Tan;               // x, y: tangents of the half field of view
uniform vec4 u_Rect;              // viewport, full resolution pixels
uniform vec4 u_SmallRect;         // viewport in the reduced target
uniform vec4 u_TexSize;           // 1 / full size, 1 / reduced size

uniform sampler3D u_GridAmbient;
uniform sampler3D u_GridDirected;
uniform sampler3D u_GridDir;
uniform vec3 u_GridScale;
uniform vec3 u_GridOffset;
uniform vec4 u_LightParams;       // x: grid present, y: scale, z: ambient without a grid

#define FLUID_MAX_DLIGHTS 16
uniform int  u_NumDlights;
uniform vec4 u_Dlights[FLUID_MAX_DLIGHTS];        // xyz origin, w radius
uniform vec4 u_DlightColors[FLUID_MAX_DLIGHTS];

uniform samplerCube u_Cube;
uniform vec4 u_CubeParams;        // x: present, y: mips

float LinearDepth(float d)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, d);
}

float WindowDepth(float z)
{
	return (u_ViewInfo.y / z - u_ViewInfo.x) / (1.0 - u_ViewInfo.x);
}

// viewport uv (0..1) to a texture coordinate of the full resolution copies
vec2 FullTex(vec2 uv)
{
	return (u_Rect.xy + uv * u_Rect.zw) * u_TexSize.xy;
}

// the eye ray through viewport uv, scaled so that its forward part is 1:
// origin + ray * z is the point at view depth z
vec3 ViewRay(vec2 uv)
{
	vec2 n = uv * 2.0 - 1.0;
	return u_ViewForward + n.x * u_Tan.x * u_ViewRight + n.y * u_Tan.y * u_ViewUp;
}

vec2 ProjectUV(vec3 p, out float w)
{
	vec4 c = u_MVP * vec4(p, 1.0);
	w = c.w;
	return c.xy / max(c.w, 0.001) * 0.5 + 0.5;
}

float SceneZ(vec2 uv)
{
	return LinearDepth(texture(u_SceneDepth, FullTex(uv)).r);
}

vec3 Hash33(vec3 p)
{
	p = fract(p * vec3(0.1031, 0.1030, 0.0973));
	p += dot(p, p.yxz + 33.33);
	return fract((p.xxy + p.yxx) * p.zyx);
}

float Hash13(vec3 p)
{
	p = fract(p * 0.1031);
	p += dot(p, p.zyx + 31.32);
	return fract((p.x + p.y) * p.z);
}

// value noise, -1..1
float Noise3(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	f = f * f * (3.0 - 2.0 * f);
	float a = mix(mix(mix(Hash13(i),                 Hash13(i + vec3(1, 0, 0)), f.x),
	                  mix(Hash13(i + vec3(0, 1, 0)), Hash13(i + vec3(1, 1, 0)), f.x), f.y),
	              mix(mix(Hash13(i + vec3(0, 0, 1)), Hash13(i + vec3(1, 0, 1)), f.x),
	                  mix(Hash13(i + vec3(0, 1, 1)), Hash13(i + vec3(1, 1, 1)), f.x), f.y), f.z);
	return a * 2.0 - 1.0;
}

float Fbm3(vec3 p)
{
	return Noise3(p) * 0.55 + Noise3(p * 2.03 + 17.1) * 0.3 + Noise3(p * 4.11 + 41.7) * 0.15;
}

// the light grid at p: ambient, directed colour and direction (to the light)
void GridLight(vec3 p, out vec3 ambient, out vec3 directed, out vec3 L)
{
	if (u_LightParams.x <= 0.0)
	{
		ambient = vec3(u_LightParams.z);
		directed = vec3(u_LightParams.z * 0.6);
		L = normalize(vec3(0.3, 0.2, 1.0));
		return;
	}
	vec3 tc = p * u_GridScale + u_GridOffset;
	ambient = texture(u_GridAmbient, tc).rgb * u_LightParams.y;
	directed = texture(u_GridDirected, tc).rgb * u_LightParams.y;
	vec3 d = texture(u_GridDir, tc).xyz * 2.0 - 1.0;
	if (dot(d, d) < 0.0001)
	{
		ambient += directed * 0.5;
		directed = vec3(0.0);
		L = vec3(0.0, 0.0, 1.0);
	}
	else
		L = normalize(d);
}

// a normalised Blinn-Phong lobe for a roughness
float SpecLobe(vec3 N, vec3 L, vec3 V, float rough)
{
	vec3 H = normalize(L + V);
	float e = 2.0 / max(rough * rough, 0.0004) - 2.0;
	return pow(max(dot(N, H), 0.0), e) * (e + 8.0) * 0.0398;
}

// dynamic lights on a surface: diffuse (wrapped by `wrap`) and specular
void Dlights(vec3 p, vec3 N, vec3 V, float rough, float wrap, inout vec3 diffuse, inout vec3 spec)
{
	for (int i = 0; i < u_NumDlights; i++)
	{
		vec3 delta = u_Dlights[i].xyz - p;
		float dist = length(delta);
		float r = u_Dlights[i].w;
		// the falloff models get from dynamic lights, faded at the radius
		float atten = 16.0 * r * r / max(dist * dist, 48.0 * 48.0) / 255.0;
		atten *= 1.0 - smoothstep(r * 0.6, r * 1.1, dist);
		if (atten <= 0.0)
			continue;
		vec3 L = delta / max(dist, 0.001);
		float nl = dot(N, L);
		diffuse += u_DlightColors[i].rgb * atten * max((nl + wrap) / (1.0 + wrap), 0.0);
		spec += u_DlightColors[i].rgb * atten * SpecLobe(N, L, V, rough) * max(nl, 0.0);
	}
}

// what a mirror direction sees: the cube map, else a guess from the light
vec3 Environment(vec3 R, float rough, vec3 ambient, vec3 directed)
{
	if (u_CubeParams.x > 0.0)
		return textureLod(u_Cube, R, rough * u_CubeParams.y).rgb;
	// no cube map: about what the surroundings send back, dim
	return ambient * (0.25 + 0.35 * clamp(R.z, 0.0, 1.0)) + directed * 0.12 * clamp(R.z * 0.5 + 0.5, 0.0, 1.0);
}

// a short screen space march of a mirror ray over the scene copy; a: confidence
vec4 ScreenReflect(vec3 P, vec3 R)
{
	float t = 2.0;
	int steps = u_ViewInfo.w >= 2.0 ? 32 : 16;
	float grow = u_ViewInfo.w >= 2.0 ? 1.2 : 1.38;
	for (int i = 0; i < steps; i++)
	{
		vec3 Q = P + R * t;
		float w;
		vec2 uv = ProjectUV(Q, w);
		if (w < 1.0 || uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)
			break;
		float qz = dot(Q - u_ViewOrigin, u_ViewForward);
		float sz = SceneZ(uv);
		if (qz > sz + 0.25 && qz < sz + 4.0 + t * 0.12)
		{
			vec2 e = min(uv, 1.0 - uv);
			float edge = smoothstep(0.0, 0.08, min(e.x, e.y));
			return vec4(texture(u_SceneColor, FullTex(uv)).rgb, edge * (1.0 - float(i) / float(steps)));
		}
		t *= grow;
	}
	return vec4(0.0);
}
