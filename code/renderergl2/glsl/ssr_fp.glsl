// Screen space reflections (r_ssr).
//
// PASS_TRACE, at half resolution: every pixel the material pass marked as
// reflective walks its mirror ray across the screen against the depth
// buffer.  Where it hits, it fetches the scene there from a mip chain of the
// frame, the level picked from the cone the surface's roughness spreads the
// ray into: polished metal reads mip 0, varnished stone a blurred level.
// Out: rgb the reflected light times the confidence, a the confidence.
//
// PASS_COMPOSITE, at full resolution, added onto the scene before tone
// mapping: the reflection weighted by lightall's environment BRDF, minus the
// cube map term the main pass already put there, by the same confidence.
// Where the ray left the screen the confidence is 0 and the cube map stays.

uniform sampler2D u_NormalMap;       // material pass: xy octahedral world normal, z roughness, a written
uniform sampler2D u_CubeTerm;        // material pass: rgb cube map term, a F0

uniform vec4 u_DepthRect;            // viewport in the full screen textures: xy origin, zw size, in uv
uniform vec4 u_Proj;                 // x: tan(fovX / 2), y: tan(fovY / 2), z: zNear, w: longest ray
uniform vec3 u_ViewRight;            // unit vectors of the view
uniform vec3 u_ViewUp;
uniform vec3 u_ViewForward;

in vec2 var_TexCoords;
out vec4 out_Color;

vec3 OctDecode(vec2 e)
{
	vec3 n = vec3(e, 1.0 - abs(e.x) - abs(e.y));
	if (n.z < 0.0)
		n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
	return normalize(n);
}

#if defined(PASS_TRACE)

#define MAX_STEPS 64

uniform sampler2D u_ScreenDepthMap;
uniform sampler2D u_SceneMap;        // the frame at half resolution, with mips

uniform vec4 u_ViewInfo;             // x: zFar / zNear, y: zFar, z: frame number, w: deepest mip
uniform vec4 u_Params;               // x: steps, y: thickness, z: roughness where reflections end, w: least roughness
uniform vec4 u_TexSize;              // xy: size of the scene mip 0 in pixels

float ViewDistance(float depth)
{
	return u_ViewInfo.y / mix(u_ViewInfo.x, 1.0, depth);
}

// view space: x right, y up, z forward, from a point in the viewport (0..1)
vec3 ViewPosition(vec2 s, float z)
{
	vec2 ndc = s * 2.0 - 1.0;
	return vec3(ndc * u_Proj.xy * z, z);
}

vec2 Project(vec3 p)
{
	return p.xy / (p.z * u_Proj.xy) * 0.5 + 0.5;
}

float SceneDistance(vec2 s)
{
	return ViewDistance(textureLod(u_ScreenDepthMap, u_DepthRect.xy + s * u_DepthRect.zw, 0.0).r);
}

// interleaved gradient noise
float Dither(vec2 p)
{
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main()
{
	vec2 uv = u_DepthRect.xy + var_TexCoords * u_DepthRect.zw;
	vec4 material = textureLod(u_NormalMap, uv, 0.0);
	float f0 = textureLod(u_CubeTerm, uv, 0.0).a;
	float roughness = max(material.z, u_Params.w);

	out_Color = vec4(0.0);
	if (f0 <= 0.0 || material.a < 0.5 || roughness >= u_Params.z)
		return;

	float z = ViewDistance(textureLod(u_ScreenDepthMap, uv, 0.0).r);
	vec3 P = ViewPosition(var_TexCoords, z);
	vec3 Nw = OctDecode(material.xy * 2.0 - 1.0);
	vec3 N = vec3(dot(Nw, u_ViewRight), dot(Nw, u_ViewUp), dot(Nw, u_ViewForward));
	vec3 R = reflect(normalize(P), N);

	// a ray back towards the camera would show what is behind it
	float facing = smoothstep(-0.6, -0.2, R.z);
	if (facing <= 0.0)
		return;

	float len = u_Proj.w;
	if (R.z < 0.0)
		len = min(len, (z - 2.0 * u_Proj.z) / -R.z);
	vec3 Q = P + R * len;

	// march in screen space, interpolating 1/z so depth stays perspective correct
	vec2 s0 = var_TexCoords;
	vec2 s1 = Project(Q);
	float k0 = 1.0 / z;
	float k1 = 1.0 / Q.z;

	// end the segment where it leaves the viewport
	vec2 d = s1 - s0;
	float tEnd = 1.0;
	if (d.x > 0.0)
		tEnd = min(tEnd, (1.0 - s0.x) / d.x);
	else if (d.x < 0.0)
		tEnd = min(tEnd, -s0.x / d.x);
	if (d.y > 0.0)
		tEnd = min(tEnd, (1.0 - s0.y) / d.y);
	else if (d.y < 0.0)
		tEnd = min(tEnd, -s0.y / d.y);
	s1 = s0 + d * tEnd;
	k1 = mix(k0, k1, tEnd);

	float steps = u_Params.x;
	float jitter = Dither(gl_FragCoord.xy + vec2(u_ViewInfo.z * 7.0, u_ViewInfo.z * 3.0));
	float prevT = 0.0;
	float prevZ = z;
	float hitT = -1.0;

	for (int i = 1; i <= MAX_STEPS; i++)
	{
		if (float(i) > steps)
			break;

		// steps grow along the ray: fine near the surface, where contact
		// reflections are, coarse far away
		float f = (float(i) - jitter) / steps;
		float t = f * f;
		float rz = 1.0 / mix(k0, k1, t);
		float dz = rz - SceneDistance(mix(s0, s1, t));
		float thickness = max(u_Params.y, abs(rz - prevZ) * 1.5);

		if (dz > 0.25 + rz * 0.001 && dz < thickness)
		{
			hitT = t;
			break;
		}

		prevT = t;
		prevZ = rz;
	}

	if (hitT < 0.0)
		return;

	// binary refinement between the last step in front and the first behind
	float lo = prevT;
	float hi = hitT;
	for (int j = 0; j < 5; j++)
	{
		float mid = 0.5 * (lo + hi);
		float rz = 1.0 / mix(k0, k1, mid);
		if (rz > SceneDistance(mix(s0, s1, mid)))
			hi = mid;
		else
			lo = mid;
	}
	hitT = hi;

	vec2 sh = mix(s0, s1, hitT);
	vec2 huv = u_DepthRect.xy + sh * u_DepthRect.zw;
	float zh = 1.0 / mix(k0, k1, hitT);
	float dist = length(ViewPosition(sh, zh) - P);

	// the back of something: the ray went through it, nothing to show
	vec4 hitMaterial = textureLod(u_NormalMap, huv, 0.0);
	vec3 Rw = R.x * u_ViewRight + R.y * u_ViewUp + R.z * u_ViewForward;
	float front = hitMaterial.a > 0.5 ? 1.0 - smoothstep(0.05, 0.35, dot(OctDecode(hitMaterial.xy * 2.0 - 1.0), Rw)) : 1.0;

	float edge = min(min(sh.x, 1.0 - sh.x), min(sh.y, 1.0 - sh.y));
	float confidence = facing * front;
	confidence *= smoothstep(0.0, 0.06, edge);
	confidence *= 1.0 - smoothstep(0.6 * u_Proj.w, u_Proj.w, dist);
	confidence *= 1.0 - smoothstep(0.6 * u_Params.z, u_Params.z, roughness);

	// the roughness spreads the ray into a cone: its width where it lands,
	// in pixels of the scene mip 0, picks the level
	float cone = roughness * roughness * 1.2;
	float pixelsPerUnit = u_TexSize.y * u_DepthRect.w / (2.0 * u_Proj.y * zh);
	float lod = clamp(log2(max(cone * dist * pixelsPerUnit, 1.0)), 0.0, u_ViewInfo.w);

	vec3 color = textureLod(u_SceneMap, huv, lod).rgb;

	out_Color = vec4(color * confidence, confidence);
}

#endif

#if defined(PASS_COMPOSITE)

uniform sampler2D u_Current;         // the traced reflections, half resolution
uniform vec4 u_Params;               // x: intensity, y: how much of the cube map term to replace, z: least roughness, w: debug view

void main()
{
	vec2 uv = u_DepthRect.xy + var_TexCoords * u_DepthRect.zw;
	vec4 cubeTerm = texture(u_CubeTerm, uv);
	vec4 material = texture(u_NormalMap, uv);
	vec4 reflection = texture(u_Current, uv);
	float roughness = max(material.z, u_Params.z);

	if (u_Params.w > 1.5)
	{
		// material view: red F0, green smoothness, blue confidence of the hit
		out_Color = vec4(cubeTerm.a, material.a > 0.5 ? 1.0 - roughness : 0.0, reflection.a, 1.0);
		return;
	}

	if (u_Params.w < 0.5 && (cubeTerm.a <= 0.0 || reflection.a <= 0.002))
		discard;

	vec3 Nw = OctDecode(material.xy * 2.0 - 1.0);
	vec2 ndc = var_TexCoords * 2.0 - 1.0;
	vec3 toPixel = normalize(u_ViewForward + ndc.x * u_Proj.x * u_ViewRight + ndc.y * u_Proj.y * u_ViewUp);
	float NE = clamp(-dot(Nw, toPixel), 0.0, 1.0);

	// lightall's EnvironmentBRDF with a grey F0
	float v = 1.0 - max(roughness, NE);
	float brdf = (v * v * v + cubeTerm.a) * u_Params.x;

	if (u_Params.w > 0.5)
	{
		// the reflections alone
		out_Color = vec4(cubeTerm.a > 0.0 ? brdf * reflection.rgb : vec3(0.0), 1.0);
		return;
	}

	out_Color = vec4(brdf * reflection.rgb - cubeTerm.rgb * (reflection.a * u_Params.y), 0.0);
}

#endif
